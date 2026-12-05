using System.IO;

namespace Microsoft.Xna.Framework.Content.Pipeline.Audio
{
    // The PS4 mixer plays PCM only, so sound effects are never ADPCM.
    internal class PlayStation4AudioProfile : AudioProfile
    {
        public override bool Supports(TargetPlatform platform)
        {
            return platform == TargetPlatform.PlayStation4;
        }

        public override ConversionQuality ConvertAudio(TargetPlatform platform, ConversionQuality quality, AudioContent content)
        {
            return DefaultAudioProfile.ConvertToFormat(content, ConversionFormat.Pcm, quality, null);
        }

        public override ConversionQuality ConvertStreamingAudio(TargetPlatform platform, ConversionQuality quality, AudioContent content, ref string outputFileName)
        {
            outputFileName = Path.ChangeExtension(outputFileName, AudioHelper.GetExtension(ConversionFormat.Vorbis));
            Directory.CreateDirectory(Path.GetDirectoryName(outputFileName));
            return DefaultAudioProfile.ConvertToFormat(content, ConversionFormat.Vorbis, quality, outputFileName);
        }
    }
}
