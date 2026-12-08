package io.github.klark231.ge3port;

import java.nio.ByteBuffer;
import java.nio.ByteOrder;

// Sound files of a PC archive made into the Switch game's (used by ArcPort). Checked against the Switch game's
// em0027_0000.arc and the PC files of the same sounds:
//  - Waves: the PC's (resource 0x724df879) are RIFF WAVE in MS-ADPCM (128 samples a block) at a rate near 48000
//    (47866..48145: resampled from the Switch's 48000 so whole blocks fill the same time). The Switch's (0x79c47b59)
//    are DSP-ADPCM at 48000: a 0x1C-byte header (version 2, channels, 0, 0, 1, bytes per channel, length in seconds,
//    a date, rate), a 0x60-byte block per channel (16 coefficients, history, sample count, rate, loop start 0, loop
//    end count-1), then each channel's frames padded to 0x100. They're decoded, put back to 48000 and encoded again.
//  - Sound banks (SBKR, 0x15d782fb) name their waves with the wave's resource hash after the path: the Switch's one.
//  - Requests (SRQR, 0x1bcc4966): the PC's have a platform word at 0x1C ("6x11"); the Switch's have 0.
final class SoundPort {
    private SoundPort() {}

    static final int WAVE_PC = 0x724df879, WAVE_NX = 0x79c47b59, BANK = 0x15d782fb, REQUEST = 0x1bcc4966;
    static final int RATE = 48000;

    // ---- banks and requests ----

    static byte[] bank(byte[] f) {
        if (f.length < 8 || f[0] != 'S' || f[1] != 'B' || f[2] != 'K' || f[3] != 'R') return null;
        byte[] out = null;
        for (int i = 4; i + 4 <= f.length; i++) {
            if ((f[i] & 0xFF) == (WAVE_PC & 0xFF) && le32(f, i) == WAVE_PC && f[i - 1] == 0) {
                if (out == null) out = f.clone();
                ByteBuffer.wrap(out).order(ByteOrder.LITTLE_ENDIAN).putInt(i, WAVE_NX);
                i += 3;
            }
        }
        return out;
    }

    static byte[] request(byte[] f) {
        if (f.length < 0x20 || f[0] != 'S' || f[1] != 'R' || f[2] != 'Q' || f[3] != 'R') return null;
        if (le32(f, 0x1C) == 0) return null;
        byte[] out = f.clone();
        out[0x1C] = out[0x1D] = out[0x1E] = out[0x1F] = 0;
        return out;
    }

    // ---- waves ----

    /** The Switch wave for a PC one, or null if it isn't an MS-ADPCM / PCM RIFF wave */
    static byte[] wave(byte[] f) {
        if (f.length < 12 || le32(f, 0) != 0x46464952 || le32(f, 8) != 0x45564157) return null;  // RIFF, WAVE
        int fmtAt = -1, fmtLen = 0, dataAt = -1, dataLen = 0;
        byte[] date = new byte[8];
        for (int i = 12; i + 8 <= f.length; ) {
            int id = le32(f, i), len = le32(f, i + 4);
            if (len < 0 || i + 8L + len > f.length) len = f.length - i - 8;
            if (id == 0x20746d66) { fmtAt = i + 8; fmtLen = len; }                     // "fmt "
            else if (id == 0x61746164) { dataAt = i + 8; dataLen = len; }              // "data"
            else if (id == 0x454d4974 && len >= 8) System.arraycopy(f, i + 8, date, 0, 8);  // "tIME"
            i += 8 + len + (len & 1);
        }
        if (fmtAt < 0 || dataAt < 0 || fmtLen < 16) return null;
        ByteBuffer fm = ByteBuffer.wrap(f, fmtAt, fmtLen).slice().order(ByteOrder.LITTLE_ENDIAN);
        int tag = fm.getShort(0) & 0xFFFF, ch = fm.getShort(2) & 0xFFFF, rate = fm.getInt(4);
        int align = fm.getShort(12) & 0xFFFF, bits = fm.getShort(14) & 0xFFFF;
        if (ch < 1 || ch > 8 || rate <= 0) return null;
        short[][] pcm;
        if (tag == 2 && fmtLen >= 22) {
            int perBlock = fm.getShort(18) & 0xFFFF, nc = fm.getShort(20) & 0xFFFF;
            if (nc < 1 || fmtLen < 22 + 4 * nc || align < 7 * ch) return null;
            int[][] coef = new int[nc][2];
            for (int k = 0; k < nc; k++) {
                coef[k][0] = fm.getShort(22 + 4 * k);
                coef[k][1] = fm.getShort(24 + 4 * k);
            }
            pcm = msadpcm(f, dataAt, dataLen, ch, align, perBlock, coef);
        } else if (tag == 1 && bits == 16) {
            int n = dataLen / (2 * ch);
            pcm = new short[ch][n];
            for (int i = 0; i < n; i++)
                for (int c = 0; c < ch; c++) pcm[c][i] = (short) (f[dataAt + (i * ch + c) * 2] & 0xFF | f[dataAt + (i * ch + c) * 2 + 1] << 8);
        } else {
            return null;
        }
        int n = pcm[0].length;
        if (rate != RATE && n > 0) {
            int m = (int) Math.round((double) n * RATE / rate);
            for (int c = 0; c < ch; c++) pcm[c] = resample(pcm[c], m, (double) rate / RATE);
            n = m;
        }
        return encode(pcm, n, date);
    }

    private static final int[] ADAPT = {230, 230, 230, 230, 307, 409, 512, 614, 768, 614, 512, 409, 307, 230, 230, 230};

    static short[][] msadpcm(byte[] f, int at, int len, int ch, int align, int perBlock, int[][] coef) {
        int blocks = len / align, rest = len % align;
        int n = blocks * perBlock + (rest >= 7 * ch ? 2 + (rest - 7 * ch) * 2 / ch : 0);
        short[][] out = new short[ch][n];
        int[] pred = new int[ch], delta = new int[ch], s1 = new int[ch], s2 = new int[ch];
        int o = 0;
        for (int b = 0; b <= blocks && o < n; b++) {
            int p = at + b * align, end = Math.min(at + len, p + align);
            if (end - p < 7 * ch) break;
            for (int c = 0; c < ch; c++) pred[c] = Math.min(coef.length - 1, f[p + c] & 0xFF);
            p += ch;
            for (int c = 0; c < ch; c++, p += 2) delta[c] = (short) (f[p] & 0xFF | f[p + 1] << 8);
            for (int c = 0; c < ch; c++, p += 2) s1[c] = (short) (f[p] & 0xFF | f[p + 1] << 8);
            for (int c = 0; c < ch; c++, p += 2) s2[c] = (short) (f[p] & 0xFF | f[p + 1] << 8);
            for (int c = 0; c < ch; c++) out[c][o] = (short) s2[c];
            if (o + 1 < n) for (int c = 0; c < ch; c++) out[c][o + 1] = (short) s1[c];
            o += 2;
            int c = 0;
            for (; p < end && o < n; p++) {
                for (int half = 0; half < 2 && o < n; half++) {
                    int nib = half == 0 ? (f[p] >> 4) & 15 : f[p] & 15;
                    int sn = nib >= 8 ? nib - 16 : nib;
                    int v = ((s1[c] * coef[pred[c]][0]) + (s2[c] * coef[pred[c]][1])) >> 8;
                    v += sn * delta[c];
                    v = Math.max(-32768, Math.min(32767, v));
                    s2[c] = s1[c];
                    s1[c] = v;
                    delta[c] = Math.max(16, (ADAPT[nib] * delta[c]) >> 8);
                    out[c][o] = (short) v;
                    if (++c == ch) { c = 0; o++; }
                }
            }
        }
        return out;
    }

    /** to m samples, reading the source step samples apart (4-point Hermite) */
    static short[] resample(short[] in, int m, double step) {
        short[] out = new short[m];
        int n = in.length;
        for (int i = 0; i < m; i++) {
            double x = i * step;
            int k = (int) x;
            double t = x - k;
            double y0 = in[Math.max(0, Math.min(n - 1, k - 1))], y1 = in[Math.min(n - 1, k)];
            double y2 = in[Math.min(n - 1, k + 1)], y3 = in[Math.min(n - 1, k + 2)];
            double c1 = 0.5 * (y2 - y0), c2 = y0 - 2.5 * y1 + 2 * y2 - 0.5 * y3, c3 = 0.5 * (y3 - y0) + 1.5 * (y1 - y2);
            long v = Math.round(((c3 * t + c2) * t + c1) * t + y1);
            out[i] = (short) Math.max(-32768, Math.min(32767, v));
        }
        return out;
    }

    // DSP-ADPCM predictors (5.11): MS-ADPCM's standard seven (8.8, x8) and a gentle one. Every frame tries each
    // with a few scales and keeps the closest, so the choice adapts to the sound.
    static final short[][] COEF = {{2048, 0}, {4096, -2048}, {0, 0}, {1536, 512}, {1920, 0}, {3680, -1664},
            {3136, -1856}, {3584, -1536}};

    static byte[] encode(short[][] pcm, int n, byte[] date) {
        int ch = pcm.length;
        int frames = (n + 13) / 14, rem = n % 14;
        int bytes = rem == 0 ? frames * 8 : (frames - 1) * 8 + 1 + (rem + 1) / 2;
        int padded = (frames * 8 + 0xFF) & ~0xFF;
        int head = 0x1C + 0x60 * ch;
        byte[] out = new byte[head + padded * ch];
        ByteBuffer b = ByteBuffer.wrap(out).order(ByteOrder.LITTLE_ENDIAN);
        b.putInt(0, 2);
        out[4] = (byte) ch;
        out[7] = 1;
        b.putInt(8, bytes).putFloat(12, (float) n / RATE);
        System.arraycopy(date, 0, out, 0x10, 8);
        b.putInt(0x18, RATE);
        for (int c = 0; c < ch; c++) {
            int h = 0x1C + 0x60 * c;
            for (int k = 0; k < 8; k++) b.putShort(h + 4 * k, COEF[k][0]).putShort(h + 4 * k + 2, COEF[k][1]);
            b.putInt(h + 0x48, n).putInt(h + 0x4C, RATE).putInt(h + 0x58, Math.max(0, n - 1));
            frames(pcm[c], n, out, head + padded * c);
        }
        return out;
    }

    private static void frames(short[] s, int n, byte[] out, int at) {
        int h1 = 0, h2 = 0;
        int[] nib = new int[14], best = new int[14];
        for (int f = 0, i0 = 0; i0 < n; f++, i0 += 14) {
            int len = Math.min(14, n - i0);
            long bestErr = Long.MAX_VALUE;
            int bestK = 0, bestS = 0, bh1 = 0, bh2 = 0;
            for (int k = 0; k < 8; k++) {
                int c1 = COEF[k][0], c2 = COEF[k][1];
                // the scale the residuals need, from the source's own history, then a step either side
                int max = 0, p1 = h1, p2 = h2;
                for (int i = 0; i < len; i++) {
                    int r = Math.abs((s[i0 + i] * 2048 - (c1 * p1 + c2 * p2)) >> 11);
                    max = Math.max(max, r);
                    p2 = p1;
                    p1 = s[i0 + i];
                }
                int s0 = 0;
                while (s0 < 11 && (7 << s0) < max) s0++;
                for (int sc = Math.max(0, s0 - 1); sc <= Math.min(11, s0 + 1); sc++) {
                    long err = 0;
                    int a1 = h1, a2 = h2;
                    for (int i = 0; i < len && err < bestErr; i++) {
                        int pred = c1 * a1 + c2 * a2;
                        long den = 2048L << sc;
                        int v = (int) Math.floorDiv(s[i0 + i] * 2048L - pred - 1024 + (den >> 1), den);
                        v = Math.max(-8, Math.min(7, v));
                        int rec = decode(v, sc, pred);
                        // the neighbour may land closer after the rounding of >> 11
                        int alt = v + (rec < s[i0 + i] ? 1 : -1);
                        if (alt >= -8 && alt <= 7) {
                            int r2 = decode(alt, sc, pred);
                            if (Math.abs(r2 - s[i0 + i]) < Math.abs(rec - s[i0 + i])) { v = alt; rec = r2; }
                        }
                        nib[i] = v;
                        long d = rec - s[i0 + i];
                        err += d * d;
                        a2 = a1;
                        a1 = rec;
                    }
                    if (err < bestErr) {
                        bestErr = err;
                        bestK = k;
                        bestS = sc;
                        bh1 = a1;
                        bh2 = a2;
                        System.arraycopy(nib, 0, best, 0, len);
                    }
                }
            }
            int p = at + f * 8;
            out[p] = (byte) ((bestK << 4) | bestS);
            for (int i = 0; i < 14; i++) {
                int v = i < len ? best[i] & 15 : 0;
                if ((i & 1) == 0) out[p + 1 + i / 2] = (byte) (v << 4);
                else out[p + 1 + i / 2] |= (byte) v;
            }
            h1 = bh1;
            h2 = bh2;
        }
    }

    static int decode(int nib, int scale, int pred) {
        int v = (((nib << scale) << 11) + 1024 + pred) >> 11;
        return Math.max(-32768, Math.min(32767, v));
    }

    private static int le32(byte[] f, int i) {
        return f[i] & 0xFF | (f[i + 1] & 0xFF) << 8 | (f[i + 2] & 0xFF) << 16 | f[i + 3] << 24;
    }
}
