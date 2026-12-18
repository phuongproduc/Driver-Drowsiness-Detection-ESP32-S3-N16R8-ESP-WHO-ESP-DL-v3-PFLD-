using System;
using System.Collections.Generic;
using System.IO;
using System.Text;

namespace Drowsy
{
    /// <summary>
    /// Reads the pixel dimensions out of a JPEG without decoding it.  The test
    /// recorder uses it so the AVI header can be written before System.Drawing
    /// (or any codec) is involved.
    /// </summary>
    public static class JpegInfo
    {
        public static bool TrySize(byte[] jpeg, out int width, out int height)
        {
            width = 0;
            height = 0;
            if (jpeg == null || jpeg.Length < 4) return false;
            if ((jpeg[0] & 0xFF) != 0xFF || (jpeg[1] & 0xFF) != 0xD8) return false;

            int i = 2;
            while (i + 3 < jpeg.Length)
            {
                if ((jpeg[i] & 0xFF) != 0xFF)
                {
                    i++;
                    continue;
                }
                while (i < jpeg.Length && (jpeg[i] & 0xFF) == 0xFF) i++;
                if (i >= jpeg.Length) break;
                int marker = jpeg[i++] & 0xFF;
                if (marker == 0xD9 || marker == 0xDA) break; // EOI / start of scan
                if (marker == 0x01 || (marker >= 0xD0 && marker <= 0xD7)) continue;
                if (i + 1 >= jpeg.Length) break;
                int len = ((jpeg[i] & 0xFF) << 8) | (jpeg[i + 1] & 0xFF);
                if (len < 2 || i + len > jpeg.Length) break;

                // SOF0..SOF15 except DHT (C4), JPG (C8), DAC (CC).
                if (marker >= 0xC0 && marker <= 0xCF &&
                    marker != 0xC4 && marker != 0xC8 && marker != 0xCC)
                {
                    if (len < 7) break;
                    height = ((jpeg[i + 3] & 0xFF) << 8) | (jpeg[i + 4] & 0xFF);
                    width = ((jpeg[i + 5] & 0xFF) << 8) | (jpeg[i + 6] & 0xFF);
                    return width > 0 && height > 0;
                }
                i += len;
            }
            return false;
        }
    }

    /// <summary>
    /// Minimal AVI 1.0 / MJPEG writer.  It stores JPEG frames as <c>00dc</c>
    /// chunks and writes an <c>idx1</c> index, so the result is a normal AVI
    /// that VLC, Windows Media Player and ffmpeg can open without a codec pack.
    /// No ffmpeg and no media foundation are available on the bench; writing
    /// the container directly is therefore the only self-contained option.
    /// </summary>
    public sealed class MjpegAviWriter : IDisposable
    {
        sealed class IndexEntry
        {
            public uint Offset;
            public uint Size;
        }

        readonly FileStream _fs;
        readonly BinaryWriter _w;
        readonly List<IndexEntry> _index = new List<IndexEntry>();
        readonly object _lock = new object();

        long _riffSizePos;
        long _hdrlSizePos;
        long _avihMicroPos, _avihMaxBytesPos, _avihBufferPos;
        long _avihTotalFramesPos, _avihWidthPos, _avihHeightPos;
        long _strhScalePos, _strhRatePos, _strhLengthPos, _strhBufferPos, _strhRectPos;
        long _strfWidthPos, _strfHeightPos, _strfSizeImagePos;
        long _moviSizePos, _moviFourccPos;

        long _firstElapsed = -1;
        long _lastElapsed;
        long _maxFrameBytes;
        int _frames;
        int _width;
        int _height;
        string _error;
        bool _closed;

        public MjpegAviWriter(string path)
        {
            if (string.IsNullOrEmpty(path)) throw new ArgumentException("avi path is empty", "path");
            _fs = new FileStream(path, FileMode.Create, FileAccess.ReadWrite, FileShare.Read);
            _w = new BinaryWriter(_fs, Encoding.ASCII, true);
            WriteHeader();
        }

        public int Frames { get { lock (_lock) { return _frames; } } }
        public int Width { get { lock (_lock) { return _width; } } }
        public int Height { get { lock (_lock) { return _height; } } }
        public string Error { get { lock (_lock) { return _error; } } }

        public bool AddFrame(byte[] jpeg, long elapsedMs)
        {
            if (jpeg == null || jpeg.Length == 0) return false;
            lock (_lock)
            {
                if (_closed) return false;
                int w, h;
                if (!JpegInfo.TrySize(jpeg, out w, out h))
                {
                    _error = "not a JPEG frame";
                    return false;
                }
                if (_frames == 0)
                {
                    _width = w;
                    _height = h;
                    PatchDimensions();
                }
                else if (w != _width || h != _height)
                {
                    _error = "JPEG size changed from " + _width + "x" + _height +
                             " to " + w + "x" + h;
                    return false;
                }

                long chunkAt = _fs.Position;
                WriteFourCC("00dc");
                WriteUInt32((uint)jpeg.Length);
                _w.Write(jpeg);
                if ((jpeg.Length & 1) != 0) _w.Write((byte)0);

                var e = new IndexEntry();
                // The idx1 offset is measured from the 'movi' FOURCC, which is
                // what most AVI readers expect (first frame = 4).
                e.Offset = (uint)(chunkAt - _moviFourccPos);
                e.Size = (uint)jpeg.Length;
                _index.Add(e);

                if (jpeg.Length > _maxFrameBytes) _maxFrameBytes = jpeg.Length;
                if (_firstElapsed < 0) _firstElapsed = elapsedMs;
                _lastElapsed = elapsedMs;
                _frames++;
                return true;
            }
        }

        public void Close()
        {
            lock (_lock)
            {
                if (_closed) return;
                _closed = true;
                try
                {
                    EndList(_moviSizePos);
                    WriteFourCC("idx1");
                    WriteUInt32((uint)(_index.Count * 16));
                    foreach (IndexEntry e in _index)
                    {
                        WriteFourCC("00dc");
                        WriteUInt32(0x10); // AVIIF_KEYFRAME
                        WriteUInt32(e.Offset);
                        WriteUInt32(e.Size);
                    }

                    long end = _fs.Position;
                    PatchUInt32(_riffSizePos, (uint)Math.Max(0, end - 8));
                    PatchUInt32(_avihTotalFramesPos, (uint)_frames);
                    PatchUInt32(_strhLengthPos, (uint)_frames);
                    PatchUInt32(_avihBufferPos, (uint)Math.Min(uint.MaxValue, _maxFrameBytes));
                    PatchUInt32(_strhBufferPos, (uint)Math.Min(uint.MaxValue, _maxFrameBytes));

                    double seconds = _firstElapsed >= 0
                        ? Math.Max(0.001, (_lastElapsed - _firstElapsed) / 1000.0)
                        : 0.0;
                    double fps = seconds > 0 && _frames > 1
                        ? (_frames - 1) / seconds
                        : 4.0;
                    if (fps < 0.1 || fps > 60.0) fps = 4.0;
                    uint scale = 1000;
                    uint rate = (uint)Math.Max(1, Math.Round(fps * scale));
                    PatchUInt32(_strhScalePos, scale);
                    PatchUInt32(_strhRatePos, rate);
                    PatchUInt32(_avihMicroPos, (uint)Math.Max(1, Math.Round(1000000.0 / fps)));
                    PatchUInt32(_avihMaxBytesPos,
                        (uint)Math.Min(uint.MaxValue, Math.Round(_maxFrameBytes * fps)));

                    _w.Flush();
                    _fs.Flush();
                }
                catch (Exception e)
                {
                    _error = e.Message;
                }
                finally
                {
                    try { _w.Dispose(); } catch (Exception) { }
                    try { _fs.Dispose(); } catch (Exception) { }
                }
            }
        }

        public void Dispose()
        {
            Close();
        }

        void WriteHeader()
        {
            WriteFourCC("RIFF");
            _riffSizePos = _fs.Position;
            WriteUInt32(0);
            WriteFourCC("AVI ");

            _hdrlSizePos = BeginList("hdrl");

            WriteFourCC("avih");
            WriteUInt32(56);
            _avihMicroPos = _fs.Position; WriteUInt32(0);
            _avihMaxBytesPos = _fs.Position; WriteUInt32(0);
            WriteUInt32(0);            // padding granularity
            WriteUInt32(0x10);         // AVIF_HASINDEX
            _avihTotalFramesPos = _fs.Position; WriteUInt32(0);
            WriteUInt32(0);            // initial frames
            WriteUInt32(1);            // one stream
            _avihBufferPos = _fs.Position; WriteUInt32(0);
            _avihWidthPos = _fs.Position; WriteUInt32(0);
            _avihHeightPos = _fs.Position; WriteUInt32(0);
            WriteUInt32(0);
            WriteUInt32(0);
            WriteUInt32(0);
            WriteUInt32(0);

            long strlSizePos = BeginList("strl");
            WriteFourCC("strh");
            WriteUInt32(56);
            WriteFourCC("vids");
            WriteFourCC("MJPG");
            WriteUInt32(0);            // flags
            WriteUInt16(0);            // priority
            WriteUInt16(0);            // language
            WriteUInt32(0);            // initial frames
            _strhScalePos = _fs.Position; WriteUInt32(1000);
            _strhRatePos = _fs.Position; WriteUInt32(4000);
            WriteUInt32(0);            // start
            _strhLengthPos = _fs.Position; WriteUInt32(0);
            _strhBufferPos = _fs.Position; WriteUInt32(0);
            WriteUInt32(0xFFFFFFFF);   // quality
            WriteUInt32(0);            // sample size
            _strhRectPos = _fs.Position;
            WriteUInt16(0); WriteUInt16(0); WriteUInt16(0); WriteUInt16(0);

            WriteFourCC("strf");
            WriteUInt32(40);
            WriteUInt32(40);           // biSize
            _strfWidthPos = _fs.Position; WriteUInt32(0);
            _strfHeightPos = _fs.Position; WriteUInt32(0);
            WriteUInt16(1);            // planes
            WriteUInt16(24);           // bits per pixel
            WriteFourCC("MJPG");       // biCompression
            _strfSizeImagePos = _fs.Position; WriteUInt32(0);
            WriteUInt32(0);            // x pixels/meter
            WriteUInt32(0);            // y pixels/meter
            WriteUInt32(0);            // colours used
            WriteUInt32(0);            // important colours
            EndList(strlSizePos);
            EndList(_hdrlSizePos);

            _moviSizePos = BeginList("movi");
            _moviFourccPos = _moviSizePos + 4;
        }

        void PatchDimensions()
        {
            PatchUInt32(_avihWidthPos, (uint)_width);
            PatchUInt32(_avihHeightPos, (uint)_height);
            PatchUInt32(_strfWidthPos, (uint)_width);
            PatchUInt32(_strfHeightPos, (uint)_height);
            PatchUInt32(_strfSizeImagePos, (uint)Math.Min(uint.MaxValue, (long)_width * _height * 3));
            PatchUInt16(_strhRectPos + 4, (ushort)Math.Min(ushort.MaxValue, _width));
            PatchUInt16(_strhRectPos + 6, (ushort)Math.Min(ushort.MaxValue, _height));
        }

        long BeginList(string fourcc)
        {
            WriteFourCC("LIST");
            long sizePos = _fs.Position;
            WriteUInt32(0);
            WriteFourCC(fourcc);
            return sizePos;
        }

        void EndList(long sizePos)
        {
            long here = _fs.Position;
            PatchUInt32(sizePos, (uint)Math.Max(0, here - (sizePos + 4)));
            _fs.Position = here;
        }

        void PatchUInt32(long at, uint value)
        {
            long keep = _fs.Position;
            _fs.Position = at;
            WriteUInt32(value);
            _fs.Position = keep;
        }

        void PatchUInt16(long at, ushort value)
        {
            long keep = _fs.Position;
            _fs.Position = at;
            WriteUInt16(value);
            _fs.Position = keep;
        }

        void WriteFourCC(string s)
        {
            if (s == null || s.Length != 4) throw new ArgumentException("fourcc must be 4 chars", "s");
            _w.Write((byte)s[0]);
            _w.Write((byte)s[1]);
            _w.Write((byte)s[2]);
            _w.Write((byte)s[3]);
        }

        void WriteUInt16(ushort v) { _w.Write(v); }
        void WriteUInt32(uint v) { _w.Write(v); }
    }
}
