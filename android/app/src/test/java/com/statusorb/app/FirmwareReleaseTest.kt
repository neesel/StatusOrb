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

    private val apiUrl = "https://api.github.com/repos/neesel/StatusOrb/releases/tags/StatusOrb-mini"
    private val assetBase = "https://github.com/neesel/StatusOrb/releases/download/StatusOrb-mini"

    private fun releaseJson(
        tag: String = "StatusOrb-mini",
        assetUrls: Map<String, String> = emptyMap(),
        draft: Boolean = false,
        prerelease: Boolean = false,
    ): ByteArray {
        val assets = listOf("firmware.json", "firmware.sig", "statusorb-1.1.8.bin").joinToString(",") { name ->
            """{"name":"$name","browser_download_url":"${assetUrls[name] ?: "$assetBase/$name"}"}"""
        }
        return """{"tag_name":"$tag","draft":$draft,"prerelease":$prerelease,"assets":[$assets]}""".toByteArray()
    }

    private fun repository(json: ByteArray, requests: MutableList<String> = mutableListOf()): FirmwareRepository {
        val bytes = manifest()
        val responses = mapOf(
            apiUrl to json,
            "$assetBase/firmware.json" to bytes,
            "$assetBase/firmware.sig" to sign(bytes),
            "$assetBase/statusorb-1.1.8.bin" to image,
        )
        return FirmwareRepository(key.public.encoded) { url, _ ->
            requests.add(url)
            responses[url] ?: error("Unexpected URL: $url")
        }
    }

    @Test fun `fixed tagged release uses signed version and downloads verified image`() {
        val requests = mutableListOf<String>()
        val repository = repository(releaseJson(), requests)
        val download = repository.latest()
        assertEquals("1.1.8", download.release.version)
        assertArrayEquals(image, repository.download(download))
        assertEquals(listOf(apiUrl, "$assetBase/firmware.json", "$assetBase/firmware.sig",
            "$assetBase/statusorb-1.1.8.bin"), requests)
    }

    @Test fun `different tag or unstable release is rejected`() {
        listOf(releaseJson(tag = "v1.1.8"), releaseJson(draft = true), releaseJson(prerelease = true))
            .forEach { json -> assertThrows(IllegalArgumentException::class.java) { repository(json).latest() } }
    }

    @Test fun `assets must belong to the exact repository and tag`() {
        val wrongLocations = mapOf(
            "firmware.json" to "https://github.com/neesel/skenmini/releases/download/StatusOrb-mini/firmware.json",
            "firmware.sig" to "https://github.com/neesel/StatusOrb/releases/download/other/firmware.sig",
            "statusorb-1.1.8.bin" to "$assetBase/../other/statusorb-1.1.8.bin",
        )
        wrongLocations.forEach { (name, url) ->
            assertThrows(IllegalArgumentException::class.java) {
                repository(releaseJson(assetUrls = mapOf(name to url))).latest()
            }
        }
    }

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
