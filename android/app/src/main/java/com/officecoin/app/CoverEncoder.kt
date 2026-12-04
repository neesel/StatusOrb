package com.officecoin.app

import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.Paint
import android.graphics.Rect
import androidx.core.graphics.createBitmap
import java.io.ByteArrayOutputStream

object CoverEncoder {
    /** Centre-crops [src] to a square, scales it to the display size and encodes a baseline JPEG. */
    fun encode(src: Bitmap): ByteArray {
        val size = Protocol.SCREEN_SIZE
        val side = minOf(src.width, src.height)
        val crop = Rect((src.width - side) / 2, (src.height - side) / 2, 0, 0).apply {
            right = left + side
            bottom = top + side
        }
        val out = createBitmap(size, size)
        Canvas(out).drawBitmap(src, crop, Rect(0, 0, size, size), Paint(Paint.FILTER_BITMAP_FLAG))

        var quality = 82
        while (true) {
            val bytes = ByteArrayOutputStream().use {
                out.compress(Bitmap.CompressFormat.JPEG, quality, it)
                it.toByteArray()
            }
            if (bytes.size <= Protocol.IMAGE_MAX_BYTES || quality <= 40) {
                out.recycle()
                return bytes
            }
            quality -= 10
        }
    }
}
