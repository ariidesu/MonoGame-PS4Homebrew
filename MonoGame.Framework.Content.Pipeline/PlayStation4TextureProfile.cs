using System;
using Microsoft.Xna.Framework.Content.Pipeline.Processors;
using Microsoft.Xna.Framework.Graphics;

namespace Microsoft.Xna.Framework.Content.Pipeline.Graphics
{
    internal class PlayStation4TextureProfile : TextureProfile
    {
        public override bool Supports(TargetPlatform platform)
        {
            return platform == TargetPlatform.PlayStation4;
        }

        private static TextureProcessorOutputFormat GetFormat(TextureProcessorOutputFormat format)
        {
            switch (format)
            {
                case TextureProcessorOutputFormat.Compressed:
                case TextureProcessorOutputFormat.DxtCompressed:
                    return TextureProcessorOutputFormat.DxtCompressed;
                case TextureProcessorOutputFormat.Color:
                case TextureProcessorOutputFormat.Color16Bit:
                    return format;
            }
            throw new PlatformNotSupportedException("PlayStation4 platform only supports DXT texture compression");
        }

        public override void Requirements(ContentProcessorContext context, TextureProcessorOutputFormat format, out bool requiresPowerOfTwo, out bool requiresSquare)
        {
            requiresPowerOfTwo = GetFormat(format) == TextureProcessorOutputFormat.DxtCompressed && context.TargetProfile == GraphicsProfile.Reach;
            requiresSquare = false;
        }

        protected override void PlatformCompressTexture(ContentProcessorContext context, TextureContent content, TextureProcessorOutputFormat format, bool isSpriteFont)
        {
            format = GetFormat(format);
            content.ConvertBitmapType(typeof(PixelBitmapContent<Vector4>));
            if (format == TextureProcessorOutputFormat.DxtCompressed)
                GraphicsUtil.CompressDxt(context, content, isSpriteFont);
            else if (format == TextureProcessorOutputFormat.Color16Bit)
                GraphicsUtil.CompressColor16Bit(context, content);
        }
    }
}
