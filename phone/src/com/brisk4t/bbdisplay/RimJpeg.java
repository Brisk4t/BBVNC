package com.brisk4t.bbdisplay;

import net.rim.device.api.system.Bitmap;
import net.rim.device.api.system.EncodedImage;

/** Tight's JPEG rectangles, decoded by the phone's own (native) image decoder. */
final class RimJpeg implements Rfb.Jpeg {
    private int[] argb = new int[0];

    public boolean decode(byte[] data, int len, int w, int h, byte[] out, boolean bigEndian) {
        Bitmap bm;
        try {
            bm = EncodedImage.createEncodedImage(data, 0, len).getBitmap();
        }
        catch (Exception e) {
            return false;
        }
        if (bm == null || bm.getWidth() != w || bm.getHeight() != h) {
            return false;
        }
        if (argb.length < w * h) {
            argb = new int[w * h];
        }
        bm.getARGB(argb, 0, w, 0, 0, w, h);
        // 8-bit RGB to RGB565 in the Frame's byte order
        for (int i = 0, o = 0; i < w * h; i++, o += 2) {
            int c = argb[i];
            int v = ((c >> 8) & 0xF800) | ((c >> 5) & 0x07E0) | ((c >> 3) & 0x001F);
            if (bigEndian) {
                out[o] = (byte) (v >> 8);
                out[o + 1] = (byte) v;
            }
            else {
                out[o] = (byte) v;
                out[o + 1] = (byte) (v >> 8);
            }
        }
        return true;
    }
}
