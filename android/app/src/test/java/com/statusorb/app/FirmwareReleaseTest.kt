package com.statusorb.app

import org.junit.Assert.*
import org.junit.Test
import java.security.KeyPairGenerator
import java.security.MessageDigest
import java.security.Signature

class FirmwareReleaseTest {
    private val key = KeyPairGenerator.getInstance("RSA").apply { initialize(3072) }.generateKeyPair()
    private val image = ByteArray(1024).apply {
        this[0] = 0xe9.toByte()
        this[12] = 9
        byteArrayOf(0x32, 0x54, 0xcd.toByte(), 0xab.toByte()).copyInto(this, 32)
        "1.1.8".toByteArray().copyInto(this, 48)
        "statusorb".toByteArray().copyInto(this, 80)
    }

    private fun manifest(hardware: String = FirmwareRelease.HARDWARE, version: String = "1.1.8",
                         app: String = version, firmware: ByteArray = image): ByteArray {
        val hash = MessageDigest.getInstance("SHA-256").digest(firmware).joinToString("") { "%02x".format(it) }
        return """{"schema":1,"hardware":"$hardware","version":"$version","app_version":"$app","image_size":1024,"sha256":"$hash","firmware_asset":"statusorb-$version.bin"}"""
            .toByteArray()
    }

    private fun sign(bytes: ByteArray): ByteArray = Signature.getInstance("SHA256withRSA").run {
        initSign(key.private)
        update(bytes)
        sign()
    }

    private fun verify(bytes: ByteArray) = FirmwareRelease.verify(bytes, sign(bytes), key.public.encoded)

    @Test fun `trusted release verifies bytes and enforces matching app and newer firmware`() {
        val release = verify(manifest())
        release.verifyImage(image)
        assertTrue(release.canInstall("1.1.8", "1.1.7"))
        assertFalse(release.canInstall("1.1.7", "1.1.7"))
        assertFalse(release.canInstall("1.1.8", "1.1.8"))
        assertFalse(release.canInstall("1.1.8", "1.1.9"))
        assertTrue(FirmwareVersion.parse("1.1.10") > FirmwareVersion.parse("1.1.9"))
    }

    @Test fun `modified manifest and untrusted key are rejected`() {
        val bytes = manifest()
        val modified = bytes.toString(Charsets.UTF_8).replace("1.1.8", "1.1.9").toByteArray()
        assertThrows(IllegalArgumentException::class.java) {
            FirmwareRelease.verify(modified, sign(bytes), key.public.encoded)
        }
        val other = KeyPairGenerator.getInstance("RSA").apply { initialize(3072) }.generateKeyPair()
        assertThrows(IllegalArgumentException::class.java) {
            FirmwareRelease.verify(bytes, sign(bytes), other.public.encoded)
        }
    }

    @Test fun `changed and truncated firmware are rejected`() {
        val release = verify(manifest())
        assertThrows(IllegalArgumentException::class.java) { release.verifyImage(image.copyOf(1000)) }
        val modified = image.copyOf().apply { this[100] = (this[100].toInt() xor 1).toByte() }
        assertThrows(IllegalArgumentException::class.java) { release.verifyImage(modified) }
    }

    @Test fun `signed incompatible or malformed metadata is rejected`() {
        assertThrows(IllegalArgumentException::class.java) { verify(manifest(hardware = "another-board")) }
        assertThrows(IllegalArgumentException::class.java) { verify(manifest(app = "1.1.7")) }
        assertThrows(IllegalArgumentException::class.java) { verify(manifest(version = "1.1.8-beta")) }
        assertThrows(IllegalArgumentException::class.java) { verify("{}".toByteArray()) }
        assertThrows(IllegalArgumentException::class.java) { verify(manifest(version = "1.1.9")).verifyImage(image) }
        val wrongChip = image.copyOf().apply { this[12] = 0 }
        assertThrows(IllegalArgumentException::class.java) {
            verify(manifest(firmware = wrongChip)).verifyImage(wrongChip)
        }
    }
}
