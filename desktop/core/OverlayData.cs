using System;

namespace Drowsy
{
    /// <summary>
    /// The 360-byte geometry block that precedes a JPEG from
    /// <c>GET /frame</c>.  Core parses it and the app draws it; no
    /// System.Drawing here.
    ///
    /// Layout (little-endian, fixed offsets, mirrored in
    /// <c>firmware/main/preview_overlay.hpp</c> and docs/protocol.md):
    ///   0 u16 magic 0x0A7D, 2 u8 version, 3 u8 flags,
    ///   4 u32 frame, 8 u32 up_ms, 12 u16 width, 14 u16 height,
    ///   16 i16 face[4], 24 i16 kp[10], 44 i16 eye_l[4], 52 i16 eye_r[4],
    ///   60 i16 axis[8], 76 i16 ang[3] (0.1 deg), 82 i16 p_eye[2] (*1000),
    ///   86 u8 lm_n, 87 u8 lm_age (20 ms units), 88 i16 lm[136].
    ///
    /// Every field is meaningful only when the matching <c>Flag*</c> bit is
    /// set; <see cref="Parse"/> returns null rather than guessing when the
    /// magic, version or dimensions are wrong.
    /// </summary>
    public sealed class OverlayData
    {
        public const int BytesOnWire = 360;
        public const ushort Magic = 0x0A7D;
        public const byte Version = 1;

        public const byte FlagFace = 1 << 0;
        public const byte FlagEyes = 1 << 1;
        public const byte FlagLm68 = 1 << 2;
        public const byte FlagPose = 1 << 3;

        int[] _face, _keypoints, _eyeLeft, _eyeRight, _axis, _landmarks;

        public int Frame { get; private set; }
        public int UpMs { get; private set; }
        public int Width { get; private set; }
        public int Height { get; private set; }
        public byte Flags { get; private set; }

        /// <summary>Detector box x0,y0,x1,y1; null unless <see cref="HasFace"/>.</summary>
        public int[] Face { get { return _face; } }
        /// <summary>MNP 5 keypoints, x,y interleaved; null when not present.</summary>
        public int[] Keypoints { get { return _keypoints; } }
        public int[] EyeLeft { get { return _eyeLeft; } }
        public int[] EyeRight { get { return _eyeRight; } }
        /// <summary>Nose x,y then the X/Y/Z tips x,y; null unless <see cref="HasPose"/>.</summary>
        public int[] Axis { get { return _axis; } }
        /// <summary>68 iBUG points, x,y interleaved; null unless <see cref="HasLandmarks"/>.</summary>
        public int[] Landmarks { get { return _landmarks; } }

        /// <summary>Classifier closed probability, or -1 when not classified.</summary>
        public float ClosedLeft { get; private set; }
        public float ClosedRight { get; private set; }

        /// <summary>Solved head pose in degrees; only meaningful with <see cref="HasPose"/>.</summary>
        public float PitchDeg { get; private set; }
        public float YawDeg { get; private set; }
        public float RollDeg { get; private set; }

        /// <summary>How old the 68 points are, or -1 when there are none.
        /// PFLD runs at ~2 Hz, so this is typically 0-500 ms.</summary>
        public int LandmarkAgeMs { get; private set; }

        public bool HasFace { get { return (_Flags(FlagFace)); } }
        public bool HasEyes { get { return (_Flags(FlagEyes)); } }
        public bool HasLandmarks { get { return (_Flags(FlagLm68)); } }
        public bool HasPose { get { return (_Flags(FlagPose)); } }

        bool _Flags(byte f) { return (Flags & f) != 0; }

        OverlayData() { }

        /// <summary>
        /// Parse one block.  Returns null for a short buffer, a wrong magic or
        /// version, or impossible dimensions; callers then drop the frame
        /// rather than draw something that is not a face.
        /// </summary>
        public static OverlayData Parse(byte[] buf, int offset, int count)
        {
            if (buf == null || offset < 0 || count < BytesOnWire ||
                offset + BytesOnWire > buf.Length)
            {
                return null;
            }
            if (U16(buf, offset) != Magic || buf[offset + 2] != Version)
            {
                return null;
            }
            int w = U16(buf, offset + 12);
            int h = U16(buf, offset + 14);
            if (w <= 0 || h <= 0 || w > 4096 || h > 4096)
            {
                return null;
            }

            var d = new OverlayData();
            d.Flags = buf[offset + 3];
            d.Frame = (int)U32(buf, offset + 4);
            d.UpMs = (int)U32(buf, offset + 8);
            d.Width = w;
            d.Height = h;
            if (d.HasFace)
            {
                d._face = I16s(buf, offset + 16, 4);
                d._keypoints = I16s(buf, offset + 24, 10);
            }
            if (d.HasEyes)
            {
                d._eyeLeft = I16s(buf, offset + 44, 4);
                d._eyeRight = I16s(buf, offset + 52, 4);
                int l = I16(buf, offset + 82);
                int r = I16(buf, offset + 84);
                d.ClosedLeft = l < 0 ? -1.0f : l / 1000.0f;
                d.ClosedRight = r < 0 ? -1.0f : r / 1000.0f;
            }
            if (d.HasPose)
            {
                d._axis = I16s(buf, offset + 60, 8);
                d.PitchDeg = I16(buf, offset + 76) / 10.0f;
                d.YawDeg = I16(buf, offset + 78) / 10.0f;
                d.RollDeg = I16(buf, offset + 80) / 10.0f;
            }
            d.LandmarkAgeMs = -1;
            int lmN = buf[offset + 86];
            int age = buf[offset + 87];
            if (d.HasLandmarks && lmN > 0 && lmN <= 68)
            {
                d._landmarks = I16s(buf, offset + 88, lmN * 2);
                d.LandmarkAgeMs = age == 255 ? -1 : age * 20;
            }
            return d;
        }

        static int U16(byte[] b, int o) { return b[o] | (b[o + 1] << 8); }

        static int I16(byte[] b, int o)
        {
            int v = U16(b, o);
            return (v >= 0x8000) ? v - 0x10000 : v;
        }

        static uint U32(byte[] b, int o)
        {
            return (uint)(b[o] | (b[o + 1] << 8) | (b[o + 2] << 16) | (b[o + 3] << 24));
        }

        static int[] I16s(byte[] b, int o, int n)
        {
            var a = new int[n];
            for (int i = 0; i < n; i++) a[i] = I16(b, o + 2 * i);
            return a;
        }
    }

    /// <summary>
    /// Letterbox arithmetic for a PictureBox in Zoom mode.  Kept here, away
    /// from System.Drawing, so the overlay mapping can be unit-tested without a
    /// window: the app draws at <c>offset + point * scale</c>.
    /// </summary>
    public static class PreviewGeometry
    {
        public static void Fit(int imageW, int imageH, int boxW, int boxH,
                               out float scale, out float offsetX, out float offsetY)
        {
            scale = 0.0f;
            offsetX = 0.0f;
            offsetY = 0.0f;
            if (imageW <= 0 || imageH <= 0 || boxW <= 0 || boxH <= 0)
            {
                return;
            }
            float s = Math.Min((float)boxW / imageW, (float)boxH / imageH);
            scale = s;
            offsetX = (boxW - imageW * s) * 0.5f;
            offsetY = (boxH - imageH * s) * 0.5f;
        }
    }
}
