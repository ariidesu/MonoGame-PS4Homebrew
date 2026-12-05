using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Text;
using System.Text.RegularExpressions;
using MonoGame.Effect.TPGParser;

namespace MonoGame.Effect
{
    // The source is also compiled to D3D9 bytecode, which decides the slots and inputs the SM6 result must match.
    class PlayStation4ShaderProfile : ShaderProfile
    {
        private static readonly Regex PixelShaderRegex = new Regex(@"^ps_(?<major>1|2|3|4|5)_(?<minor>0|1|)$", RegexOptions.Compiled);
        private static readonly Regex VertexShaderRegex = new Regex(@"^vs_(?<major>1|2|3|4|5)_(?<minor>0|1|)$", RegexOptions.Compiled);

        private static readonly string[] UsageNames = { "POSITION", "BLENDWEIGHT", "BLENDINDICES", "NORMAL", "PSIZE", "TEXCOORD", "TANGENT",
            "BINORMAL", "TESSFACTOR", "POSITIONT", "COLOR", "FOG", "DEPTH", "SAMPLE" };
        private const int UsageColor = 10, UsageTexCoord = 5;

        private const uint BlobMagic = 0x3453474D;
        private const int SbCommon = 0x24 + 0x10;
        // Descriptor tables live in the 4 GB window at this address high word; the PS4 MGG maps its descriptor ring there.
        private const int DescriptorAddressHigh = 6;

        public PlayStation4ShaderProfile()
            : base("PlayStation4", 40)
        {
        }

        internal override void AddMacros(Dictionary<string, string> macros)
        {
            macros.Add("PLAYSTATION4", "1");
        }

        internal override void ValidateShaderModels(PassInfo pass)
        {
            int major, minor;

            if (!string.IsNullOrEmpty(pass.vsFunction))
            {
                ParseShaderModel(pass.vsModel, VertexShaderRegex, out major, out minor);
                if (major < 2 || major > 3)
                    throw new Exception(String.Format("Invalid profile '{0}'. Vertex shader '{1}' must be SM 2.0 or 3.0!", pass.vsModel, pass.vsFunction));
            }

            if (!string.IsNullOrEmpty(pass.psFunction))
            {
                ParseShaderModel(pass.psModel, PixelShaderRegex, out major, out minor);
                if (major < 2 || major > 3)
                    throw new Exception(String.Format("Invalid profile '{0}'. Pixel shader '{1}' must be SM 2.0 or 3.0!", pass.psModel, pass.psFunction));
            }
        }

        class LegacyShader
        {
            public readonly List<(int usage, int index)> inputs = new List<(int, int)>();
            public readonly Dictionary<string, (int slot, MojoShader.MOJOSHADER_samplerType type)> samplers = new Dictionary<string, (int, MojoShader.MOJOSHADER_samplerType)>();
            public readonly List<MojoShader.MOJOSHADER_symbol> uniforms = new List<MojoShader.MOJOSHADER_symbol>();
        }

        internal override ShaderData CreateShader(ShaderResult shaderResult, string shaderFunction, string shaderProfile, bool isVertexShader, EffectObject effect, ref string errorsAndWarnings)
        {
            var legacy = ReadLegacy(EffectObject.CompileHLSL(shaderResult, shaderFunction, shaderProfile, ref errorsAndWarnings), isVertexShader);

            var workDir = Path.Combine(Path.GetTempPath(), "mgfx-ps4-" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(workDir);
            try
            {
                var hlslFile = Path.Combine(workDir, "shader.hlsl");
                var spvFile = Path.Combine(workDir, "shader.spv");
                var reflectFile = Path.Combine(workDir, "shader.txt");
                var sbFile = Path.Combine(workDir, "shader.sb");

                File.WriteAllText(hlslFile, ConvertSource(shaderResult.FileContent, shaderFunction, isVertexShader, legacy));
                // HLSL 2018 keeps the legacy rules (vector ternaries, implicit conversions) the source was written for.
                Run("dxc", string.Format("-spirv -HV 2018 -T {0}_6_0 -E {1} -fspv-entrypoint-name=main -fvk-use-dx-layout -fvk-bind-globals 0 0 -Fc \"{2}\" -Fo \"{3}\" \"{4}\"",
                    isVertexShader ? "vs" : "ps", shaderFunction, reflectFile, spvFile, hlslFile), ref errorsAndWarnings);
                Run("opengnm-psbc", string.Format("-4 -a {3:x} -s {0} -f \"{1}\" -o \"{2}\"", isVertexShader ? "vertex" : "fragment", spvFile, sbFile, DescriptorAddressHigh), ref errorsAndWarnings);

                return Build(File.ReadAllText(reflectFile), File.ReadAllBytes(sbFile), shaderResult, isVertexShader, legacy, effect);
            }
            catch (InvalidDataException e)
            {
                errorsAndWarnings += string.Format("{0}({1}): PlayStation4: {2}\n", shaderResult.FilePath, shaderFunction, e.Message);
                throw new ShaderCompilerException();
            }
            finally
            {
                try { Directory.Delete(workDir, true); } catch { }
            }
        }

        private static void Run(string tool, string args, ref string errorsAndWarnings)
        {
            var info = new ProcessStartInfo(tool, args)
            {
                CreateNoWindow = true,
                UseShellExecute = false,
                RedirectStandardOutput = true,
                RedirectStandardError = true,
            };
            using (var process = Process.Start(info))
            {
                var stdout = process.StandardOutput.ReadToEndAsync();
                var stderr = process.StandardError.ReadToEnd();
                process.WaitForExit();
                errorsAndWarnings += stderr;
                if (process.ExitCode != 0)
                {
                    errorsAndWarnings += string.Format("{0} returned error code '{1}'.\n{2}", tool, process.ExitCode, stdout.Result);
                    throw new ShaderCompilerException();
                }
            }
        }

        private static LegacyShader ReadLegacy(byte[] bytecode, bool isVertexShader)
        {
            var legacy = new LegacyShader();
            var tokens = new uint[bytecode.Length / 4];
            Buffer.BlockCopy(bytecode, 0, tokens, 0, tokens.Length * 4);
            var major = (tokens[0] >> 8) & 0xFF;
            var samplerTypes = new Dictionary<int, MojoShader.MOJOSHADER_samplerType>();
            for (var i = 1; i < tokens.Length && tokens[i] != 0xFFFF;)
            {
                var token = tokens[i];
                if ((token & 0xFFFF) == 0xFFFE)
                {
                    i += 1 + (int)((token >> 16) & 0x7FFF);
                    continue;
                }
                if ((token & 0xFFFF) == 0x1F)
                {
                    var usage = tokens[i + 1];
                    var dst = tokens[i + 2];
                    var regType = ((dst >> 28) & 7) | ((dst >> 8) & 0x18);
                    var regNum = (int)(dst & 0x7FF);
                    if (regType == 10)
                    {
                        var type = (usage >> 27) & 0xF;
                        samplerTypes[regNum] = type == 3 ? MojoShader.MOJOSHADER_samplerType.MOJOSHADER_SAMPLER_CUBE :
                            type == 4 ? MojoShader.MOJOSHADER_samplerType.MOJOSHADER_SAMPLER_VOLUME : MojoShader.MOJOSHADER_samplerType.MOJOSHADER_SAMPLER_2D;
                    }
                    else if (regType == 1)
                        legacy.inputs.Add(isVertexShader || major >= 3 ? ((int)(usage & 0x1F), (int)((usage >> 16) & 0xF)) : (UsageColor, regNum));
                    else if (regType == 3 && !isVertexShader)
                        legacy.inputs.Add((UsageTexCoord, regNum));
                }
                i += 1 + (int)((token >> 24) & 0xF);
            }

            var parseData = MarshalHelper.Unmarshal<MojoShader.MOJOSHADER_parseData>(MojoShader.NativeMethods.MOJOSHADER_parse(
                "glsl", bytecode, bytecode.Length, IntPtr.Zero, 0, IntPtr.Zero, 0, IntPtr.Zero, IntPtr.Zero, IntPtr.Zero));
            if (parseData.error_count > 0)
                throw new InvalidDataException(MarshalHelper.UnmarshalArray<MojoShader.MOJOSHADER_error>(parseData.errors, parseData.error_count)[0].error);
            foreach (var symbol in MarshalHelper.UnmarshalArray<MojoShader.MOJOSHADER_symbol>(parseData.symbols, parseData.symbol_count))
            {
                if (symbol.register_set == MojoShader.MOJOSHADER_symbolRegisterSet.MOJOSHADER_SYMREGSET_SAMPLER)
                {
                    if (samplerTypes.TryGetValue((int)symbol.register_index, out var type))
                        legacy.samplers[symbol.name] = ((int)symbol.register_index, type);
                }
                else
                    legacy.uniforms.Add(symbol);
            }
            if (legacy.samplers.Count != samplerTypes.Count)
                throw new InvalidDataException("a sampler register has no name in the D3D9 symbol table");
            return legacy;
        }

        private static int SemanticId(string semantic)
        {
            var match = Regex.Match(semantic.ToUpperInvariant(), @"^([A-Z_]+?)(\d*)$");
            var usage = match.Success ? Array.IndexOf(UsageNames, match.Groups[1].Value) : -1;
            var index = match.Groups[2].Length > 0 ? int.Parse(match.Groups[2].Value) : 0;
            if (usage < 0 || index > 15)
                throw new InvalidDataException(string.Format("unsupported semantic '{0}'", semantic));
            return usage * 16 + index;
        }

        private static int MatchingParen(string text, int open)
        {
            var depth = 0;
            for (var i = open; i < text.Length; i++)
            {
                if (text[i] == '(')
                    depth++;
                else if (text[i] == ')' && --depth == 0)
                    return i;
            }
            throw new InvalidDataException("unbalanced parentheses");
        }

        private static List<string> SplitArguments(string text)
        {
            var args = new List<string>();
            int depth = 0, start = 0;
            for (var i = 0; i < text.Length; i++)
            {
                if (text[i] == '(' || text[i] == '[')
                    depth++;
                else if (text[i] == ')' || text[i] == ']')
                    depth--;
                else if (text[i] == ',' && depth == 0)
                {
                    args.Add(text.Substring(start, i - start).Trim());
                    start = i + 1;
                }
            }
            args.Add(text.Substring(start).Trim());
            return args;
        }

        private static string ReplaceGlobal(string source, Regex regex, MatchEvaluator evaluator)
        {
            var depth = new int[source.Length + 1];
            for (var i = 0; i < source.Length; i++)
                depth[i + 1] = depth[i] + (source[i] == '{' ? 1 : source[i] == '}' ? -1 : 0);
            return regex.Replace(source, m => depth[m.Index] == 0 ? evaluator(m) : m.Value);
        }

        private static string RewriteSemantics(string text, Func<string, string, string> rewrite)
        {
            return Regex.Replace(text, @"(?<decl>[^;,{}:]*?[\w\]])\s*:\s*(?<sem>[A-Za-z_]\w*)(?=\s*[;,]|\s*$)", m =>
                m.Groups["sem"].Value == "register" || m.Groups["sem"].Value == "packoffset" ? m.Value : rewrite(m.Groups["decl"].Value, m.Groups["sem"].Value));
        }

        private static string ConvertSource(string source, string entry, bool isVertexShader, LegacyShader legacy)
        {
            source = Regex.Replace(source, @"//[^\n]*|/\*.*?\*/", " ", RegexOptions.Singleline);

            // Legacy texture objects only name a sampler_state's texture, which the effect reader has already taken.
            source = ReplaceGlobal(source, new Regex(@"\btexture(?:1D|2D|3D|CUBE)?\s+\w+\s*(?:<[^>]*>)?\s*;"), m => "");
            source = ReplaceGlobal(source, new Regex(@":\s*register\s*\(\s*(?:\w+\s*,\s*)?c\d+\s*\)"), m => "");
            // Semantics on uniforms (WORLD_TRANSPOSE and the like) are effect annotations, not shader IO.
            source = ReplaceGlobal(source, new Regex(@"(?<decl>\b\w+\s+\w+\s*(?:\[[^\]]*\])?)\s*:\s*(?!register\b|packoffset\b)[A-Za-z_]\w*(?=\s*[;=])"),
                m => m.Groups["decl"].Value);

            var spareSlot = 15;
            var samplerKinds = new Dictionary<string, string>();
            source = ReplaceGlobal(source, new Regex(
                @"\b(?<kind>sampler|sampler1D|sampler2D|sampler3D|samplerCUBE)\s+(?<name>\w+)\s*(?::\s*register\s*\(\s*s\d+\s*\))?\s*(?:=\s*(?:sampler_state)?\s*(?:\{[^}]*\})?\s*)?;"), m =>
            {
                var name = m.Groups["name"].Value;
                var kind = m.Groups["kind"].Value;
                var slot = spareSlot--;
                if (legacy.samplers.TryGetValue(name, out var used))
                {
                    slot = used.slot;
                    kind = used.type == MojoShader.MOJOSHADER_samplerType.MOJOSHADER_SAMPLER_CUBE ? "samplerCUBE" :
                        used.type == MojoShader.MOJOSHADER_samplerType.MOJOSHADER_SAMPLER_VOLUME ? "sampler3D" : "sampler2D";
                }
                samplerKinds[name] = kind;
                var texture = kind == "samplerCUBE" ? "TextureCube" : kind == "sampler3D" ? "Texture3D" : "Texture2D";
                return string.Format("{0}<float4> {1}_mgtex : register(t{2}); SamplerState {1} : register(s{3});", texture, name, 2 * slot + 1, 2 * slot + 2);
            });
            if (legacy.samplers.Keys.Any(e => !samplerKinds.ContainsKey(e)))
                throw new InvalidDataException("a used sampler has no global declaration");

            for (Match call; (call = Regex.Match(source, @"\b(?<fn>tex(?:2D|3D|CUBE)(?:lod|bias|grad|proj)?)\s*\(", RegexOptions.RightToLeft)).Success;)
            {
                var open = call.Index + call.Length - 1;
                var close = MatchingParen(source, open);
                var args = SplitArguments(source.Substring(open + 1, close - open - 1));
                var fn = call.Groups["fn"].Value;
                if (!samplerKinds.ContainsKey(args[0]))
                    throw new InvalidDataException(string.Format("{0} needs a global sampler, got '{1}'", fn, args[0]));
                var coord = fn.StartsWith("tex2D") ? "xy" : "xyz";
                var suffix = fn.Substring(fn.StartsWith("texCUBE") ? 7 : 5);
                string sample;
                if (suffix == "" && args.Count == 4 || suffix == "grad")
                    sample = string.Format("SampleGrad({0}, {1}, {2}, {3})", args[0], args[1], args[2], args[3]);
                else if (suffix == "")
                    sample = string.Format("Sample({0}, {1})", args[0], args[1]);
                else if (suffix == "lod")
                    sample = string.Format("SampleLevel({0}, ({1}).{2}, ({1}).w)", args[0], args[1], coord);
                else if (suffix == "bias")
                    sample = string.Format("SampleBias({0}, ({1}).{2}, ({1}).w)", args[0], args[1], coord);
                else
                    sample = string.Format("Sample({0}, ({1}).{2} / ({1}).w)", args[0], args[1], coord);
                source = source.Substring(0, call.Index) + args[0] + "_mgtex." + sample + source.Substring(close + 1);
            }

            var structs = new Dictionary<string, Match>();
            foreach (Match s in Regex.Matches(source, @"\bstruct\s+(?<name>\w+)\s*\{(?<body>[^{}]*)\}"))
                structs[s.Groups["name"].Value] = s;

            Match definition = null;
            var close2 = 0;
            foreach (Match m in Regex.Matches(source, @"(?<ret>\w+)\s+" + Regex.Escape(entry) + @"\s*\("))
            {
                var end = MatchingParen(source, m.Index + m.Length - 1);
                if (Regex.IsMatch(source.Substring(end + 1), @"^\s*(?::\s*\w+\s*)?\{"))
                {
                    definition = m;
                    close2 = end;
                    break;
                }
            }
            if (definition == null)
                throw new InvalidDataException("entry point definition not found");

            var spareLocation = 16;
            Func<string, string, string> input = (decl, sem) =>
            {
                if (isVertexShader)
                {
                    var location = legacy.inputs.IndexOf((SemanticId(sem) / 16, SemanticId(sem) % 16));
                    return string.Format("[[vk::location({0})]] {1} : {2}", location >= 0 ? location : spareLocation++, decl.Trim(), sem);
                }
                return decl + " : " + (sem.ToUpperInvariant() == "VPOS" ? "SV_Position" : sem);
            };
            Func<string, string, string> output = (decl, sem) =>
            {
                var upper = sem.ToUpperInvariant();
                if (isVertexShader)
                    return decl + " : " + (upper == "POSITION" || upper == "POSITION0" ? "SV_Position" : sem);
                if (upper.StartsWith("COLOR"))
                    return decl + " : SV_Target" + (upper.Length > 5 ? upper.Substring(5) : "0");
                return decl + " : " + (upper == "DEPTH" || upper == "DEPTH0" ? "SV_Depth" : sem);
            };

            var edits = new SortedDictionary<int, (int length, string text)>();
            var openParen = definition.Index + definition.Length - 1;
            var parameters = new StringBuilder();
            foreach (var parameter in SplitArguments(source.Substring(openParen + 1, close2 - openParen - 1)))
            {
                if (parameter.Length == 0)
                    continue;
                var words = Regex.Match(parameter, @"^(?<mods>(?:(?:in|out|inout|uniform|const)\s+)*)(?<type>\w+)\s+\w+");
                var isOutput = Regex.IsMatch(words.Groups["mods"].Value, @"\b(?:out|inout)\b");
                var isUniform = Regex.IsMatch(words.Groups["mods"].Value, @"\buniform\b");
                if (!isUniform && structs.TryGetValue(words.Groups["type"].Value, out var s))
                {
                    var body = s.Groups["body"];
                    edits[body.Index] = (body.Length, RewriteSemantics(body.Value, isOutput ? output : input));
                }
                parameters.Append(parameters.Length > 0 ? ", " : "").Append(isUniform ? parameter : RewriteSemantics(parameter, isOutput ? output : input));
            }

            var wrapper = "";
            var tail = Regex.Match(source.Substring(close2 + 1), @"^\s*:\s*(?<sem>\w+)");
            var returnType = definition.Groups["ret"].Value;
            if (tail.Success)
                edits[close2 + 1] = (tail.Length, " " + output("", tail.Groups["sem"].Value).Trim());
            else if (structs.TryGetValue(returnType, out var returned))
            {
                var body = returned.Groups["body"];
                if (edits.ContainsKey(body.Index))
                {
                    // One struct for input and output: the body keeps it, a wrapper entry copies the result into an output struct.
                    var arguments = SplitArguments(parameters.ToString()).Select(e => Regex.Match(e, @"(\w+)\s*(?:\[[^\]]*\])?\s*(?::\s*\w+)?\s*$").Groups[1].Value);
                    var members = Regex.Matches(body.Value, @"(?<name>\w+)\s*(?:\[[^\]]*\])?\s*:\s*\w+\s*;").Cast<Match>().Select(e => e.Groups["name"].Value);
                    wrapper = string.Format("\nstruct {0}_mgout {{{1}}};\n{0}_mgout {2}({3}) {{ {0} r = {2}_mgbody({4}); {0}_mgout o; {5} return o; }}\n",
                        returnType, RewriteSemantics(body.Value, output), entry, parameters, string.Join(", ", arguments), string.Join(" ", members.Select(e => "o." + e + " = r." + e + ";")));
                    var nameIndex = source.IndexOf(entry, definition.Index + returnType.Length);
                    edits[nameIndex] = (entry.Length, entry + "_mgbody");
                }
                else
                    edits[body.Index] = (body.Length, RewriteSemantics(body.Value, output));
            }
            if (wrapper.Length == 0)
                edits[openParen + 1] = (close2 - openParen - 1, parameters.ToString());

            foreach (var edit in edits.Reverse())
                source = source.Substring(0, edit.Key) + edit.Value.text + source.Substring(edit.Key + edit.Value.length);
            return source + wrapper;
        }

        // dxc names HLSL floatMxN %matMvNfloat (one vector per row); ConstantBufferData reads the first digit as columns.
        private static string ToConstantBufferType(string type)
        {
            var matrix = Regex.Match(type, @"^%mat(\d)v(\d)(.*)$");
            return matrix.Success ? "%mat" + matrix.Groups[2].Value + "v" + matrix.Groups[1].Value + matrix.Groups[3].Value : type;
        }

        private ShaderData Build(string reflection, byte[] sb, ShaderResult shaderResult, bool isVertexShader, LegacyShader legacy, EffectObject effect)
        {
            var names = new Dictionary<string, string>();
            var bindings = new Dictionary<string, int>();
            var locations = new Dictionary<string, int>();
            var memberNames = new Dictionary<string, Dictionary<int, string>>();
            var memberOffsets = new Dictionary<string, Dictionary<int, int>>();
            var structTypes = new Dictionary<string, string[]>();
            var arrayStrides = new Dictionary<string, int>();
            foreach (var line in reflection.Split('\n'))
            {
                var data = line.Trim().Split(new[] { ' ' }, StringSplitOptions.RemoveEmptyEntries);
                if (data.Length < 3)
                    continue;
                if (data[0] == "OpName")
                    names[data[1]] = data[2].Trim('"');
                else if (data[0] == "OpMemberName")
                {
                    if (!memberNames.ContainsKey(data[1]))
                        memberNames[data[1]] = new Dictionary<int, string>();
                    memberNames[data[1]][int.Parse(data[2])] = data[3].Trim('"');
                }
                else if (data[0] == "OpDecorate" && data.Length > 3 && data[2] == "Binding")
                    bindings[data[1]] = int.Parse(data[3]);
                else if (data[0] == "OpDecorate" && data.Length > 3 && data[2] == "Location")
                    locations[data[1]] = int.Parse(data[3]);
                else if (data[0] == "OpDecorate" && data.Length > 3 && data[2] == "ArrayStride")
                    arrayStrides[data[1]] = int.Parse(data[3]);
                else if (data[0] == "OpMemberDecorate" && data.Length > 4 && data[3] == "Offset")
                {
                    if (!memberOffsets.ContainsKey(data[1]))
                        memberOffsets[data[1]] = new Dictionary<int, int>();
                    memberOffsets[data[1]][int.Parse(data[2])] = int.Parse(data[4]);
                }
                else if (data[1] == "=" && data[2] == "OpTypeStruct")
                    structTypes[data[0]] = data.Skip(3).ToArray();
            }
            Func<string, string> idOf = name => names.FirstOrDefault(e => e.Value == name).Key;

            foreach (var sampler in legacy.samplers)
            {
                var textureId = idOf(sampler.Key + "_mgtex");
                var samplerId = idOf(sampler.Key);
                if (textureId == null || samplerId == null || !bindings.TryGetValue(textureId, out var textureBinding) || !bindings.TryGetValue(samplerId, out var samplerBinding)
                    || textureBinding != 2 * sampler.Value.slot + 1 || samplerBinding != 2 * sampler.Value.slot + 2)
                    throw new InvalidDataException(string.Format("sampler '{0}' did not keep slot {1}", sampler.Key, sampler.Value.slot));
            }

            var cbuffer = new ConstantBufferData("global");
            var globals = structTypes.Keys.FirstOrDefault(e => names.TryGetValue(e, out var n) && n.StartsWith("type.") && memberNames.ContainsKey(e));
            if (globals != null)
            {
                var globalsVariable = bindings.Keys.FirstOrDefault(e => names.TryGetValue(e, out var n) && "type." + n == names[globals]);
                if (globalsVariable == null || bindings[globalsVariable] != 0)
                    throw new InvalidDataException("the constant buffer is not at binding 0");
                foreach (var member in memberNames[globals])
                {
                    var type = structTypes[globals][member.Key];
                    var count = 0;
                    if (type.StartsWith("%_arr_"))
                    {
                        // %_arr_<element type>_uint_<count>; the runtime packs each element in whole 16-byte registers.
                        var split = type.LastIndexOf("_uint_", StringComparison.Ordinal);
                        if (split < 0 || !int.TryParse(type.Substring(split + 6), out count) || !arrayStrides.TryGetValue(type, out var stride))
                            throw new InvalidDataException(string.Format("uniform array '{0}' has no length or stride", member.Value));
                        type = "%" + type.Substring(6, split - 6);
                        cbuffer.AddParameter(member.Value, ToConstantBufferType(type), count, memberOffsets[globals][member.Key]);
                        var element = cbuffer.Parameters.First(e => e.name == member.Value);
                        var registers = element.class_ == EffectObject.D3DXPARAMETER_CLASS.MATRIX_COLUMNS ? element.columns : element.rows;
                        if (stride != registers * 16)
                            throw new InvalidDataException(string.Format("uniform array '{0}' has a {1}-byte stride, the runtime packs {2}", member.Value, stride, registers * 16));
                        continue;
                    }
                    cbuffer.AddParameter(member.Value, ToConstantBufferType(type), 0, memberOffsets[globals][member.Key]);
                }
            }
            foreach (var uniform in legacy.uniforms)
            {
                var parameter = cbuffer.Parameters.FirstOrDefault(e => e.name == uniform.name);
                if (parameter == null || parameter.rows * parameter.columns != uniform.info.rows * uniform.info.columns ||
                    parameter.element_count != (uniform.info.elements > 1 ? uniform.info.elements : 0))
                    throw new InvalidDataException(string.Format("uniform '{0}' did not convert", uniform.name));
            }

            if (BitConverter.ToUInt32(sb, 0x24) != 0x72646853)
                throw new InvalidDataException("opengnm-psbc wrote no shader binary");
            var usageSlots = sb[SbCommon + 3];
            var attributes = new List<ShaderData.Attribute>();
            if (isVertexShader)
            {
                if (sb[SbCommon + 0x24] != legacy.inputs.Count)
                    throw new InvalidDataException(string.Format("{0} vertex inputs instead of {1}", sb[SbCommon + 0x24], legacy.inputs.Count));
                for (var i = 0; i < legacy.inputs.Count; i++)
                {
                    var id = idOf("in.var." + names.Values.Where(e => e.StartsWith("in.var.")).Select(e => e.Substring(7))
                        .FirstOrDefault(e => SemanticId(e) == legacy.inputs[i].usage * 16 + legacy.inputs[i].index));
                    if (id == null || !locations.TryGetValue(id, out var location) || location != i)
                        throw new InvalidDataException(string.Format("vertex input {0}{1} is not at location {2}", UsageNames[legacy.inputs[i].usage], legacy.inputs[i].index, i));
                    attributes.Add(new ShaderData.Attribute
                    {
                        name = string.Empty,
                        usage = EffectObject.ToXNAVertexElementUsage((MojoShader.MOJOSHADER_usage)legacy.inputs[i].usage),
                        index = legacy.inputs[i].index,
                    });
                }

                var exports = names.Where(e => e.Value.StartsWith("out.var.")).OrderBy(e => locations[e.Key]).Select(e => SemanticId(e.Value.Substring(8))).ToList();
                if (sb[SbCommon + 0x25] != exports.Count)
                    throw new InvalidDataException(string.Format("{0} vertex outputs exported instead of {1}", sb[SbCommon + 0x25], exports.Count));
                var table = SbCommon + 0x28 + 4 * usageSlots + 4 * legacy.inputs.Count;
                for (var i = 0; i < exports.Count; i++)
                    sb[table + 2 * i] = (byte)exports[i];
            }
            else
            {
                var used = legacy.inputs.Select(e => e.usage * 16 + e.index).ToList();
                var inputs = names.Where(e => e.Value.StartsWith("in.var.") && used.Contains(SemanticId(e.Value.Substring(7))))
                    .OrderBy(e => locations[e.Key]).Select(e => SemanticId(e.Value.Substring(7))).ToList();
                if (inputs.Count != used.Count || sb[SbCommon + 0x38] != used.Count)
                    throw new InvalidDataException(string.Format("{0} pixel inputs read instead of {1}", sb[SbCommon + 0x38], used.Count));
                var table = SbCommon + 0x3C + 4 * usageSlots;
                for (var i = 0; i < inputs.Count; i++)
                    sb[table + 2 * i] = (byte)inputs[i];
            }

            var shaderData = new ShaderData(isVertexShader, effect.Shaders.Count, sb);
            shaderData._attributes = attributes.ToArray();

            var samplers = new List<ShaderData.Sampler>();
            uint slotMask = 0;
            foreach (var sampler in legacy.samplers.OrderBy(e => e.Value.slot))
            {
                var s = new ShaderData.Sampler
                {
                    parameter = -1,
                    samplerName = sampler.Key,
                    parameterName = sampler.Key,
                    textureSlot = sampler.Value.slot,
                    samplerSlot = sampler.Value.slot,
                    type = sampler.Value.type,
                };
                if (shaderResult.ShaderInfo.SamplerStates.TryGetValue(sampler.Key, out var state))
                {
                    s.state = state.State;
                    s.parameterName = state.TextureName ?? sampler.Key;
                }
                samplers.Add(s);
                slotMask |= 1u << sampler.Value.slot;
            }
            shaderData._samplers = samplers.ToArray();

            var cbuffers = new List<int>();
            if (cbuffer.Size > 0)
            {
                var match = effect.ConstantBuffers.FindIndex(e => e.SameAs(cbuffer));
                if (match == -1)
                {
                    match = effect.ConstantBuffers.Count;
                    effect.ConstantBuffers.Add(cbuffer);
                }
                cbuffers.Add(match);
            }
            shaderData._cbuffers = cbuffers.ToArray();

            using (var stream = new MemoryStream())
            using (var writer = new BinaryWriter(stream))
            {
                writer.Write(BlobMagic);
                writer.Write(slotMask);
                writer.Write(cbuffers.Count);
                writer.Write(sb);
                shaderData.ShaderCode = stream.ToArray();
            }

            effect.Shaders.Add(shaderData);
            return shaderData;
        }
    }
}
