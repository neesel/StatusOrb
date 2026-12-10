package com.statusorb.app

import com.google.gson.JsonParser
import java.io.ByteArrayOutputStream
import java.io.IOException
import java.net.HttpURLConnection
import java.net.URI
import java.security.KeyFactory
import java.security.MessageDigest
import java.security.Signature
import java.security.spec.X509EncodedKeySpec

data class FirmwareVersion(val major: Int, val minor: Int, val patch: Int) : Comparable<FirmwareVersion> {
    override fun compareTo(other: FirmwareVersion): Int =
        compareValuesBy(this, other, { it.major }, { it.minor }, { it.patch })

    companion object {
        fun parse(text: String): FirmwareVersion {
            require(Regex("(0|[1-9][0-9]{0,5})\\.(0|[1-9][0-9]{0,5})\\.(0|[1-9][0-9]{0,5})").matches(text)) {
                "Invalid firmware version"
            }
            val parts = text.split('.').map { it.toInt() }
            return FirmwareVersion(parts[0], parts[1], parts[2])
        }
    }
}

data class FirmwareRelease(
    val version: String,
    val appVersion: String,
    val size: Int,
    val sha256: String,
    val asset: String,
) {
    fun canInstall(app: String, running: String): Boolean =
        appVersion == app && FirmwareVersion.parse(version) > FirmwareVersion.parse(running)

    fun verifyImage(image: ByteArray) {
        require(image.size == size) { "Firmware size does not match signed release" }
        val actual = MessageDigest.getInstance("SHA-256").digest(image)
        val expected = sha256.chunked(2).map { it.toInt(16).toByte() }.toByteArray()
        require(MessageDigest.isEqual(actual, expected)) { "Firmware does not match signed release" }
        require(image[0] == 0xe9.toByte() && image[12] == 9.toByte() && image[13] == 0.toByte() &&
            image.copyOfRange(32, 36).contentEquals(byteArrayOf(0x32, 0x54, 0xcd.toByte(), 0xab.toByte()))) {
            "Not an ESP32-S3 application image"
        }
        fun text(start: Int): String {
            val field = image.copyOfRange(start, start + 32)
            val end = field.indexOf(0)
            require(end > 0) { "Invalid embedded firmware metadata" }
            return field.copyOf(end).toString(Charsets.US_ASCII)
        }
        require(text(48) == version && text(80) == "statusorb") { "Embedded firmware version or project does not match release" }
    }

    companion object {
        const val HARDWARE = "waveshare-esp32s3-touch-amoled-1.32"
        const val MAX_IMAGE = 3 * 1024 * 1024

        fun verify(manifest: ByteArray, signature: ByteArray, publicKey: ByteArray): FirmwareRelease {
            require(manifest.size <= 8192) { "Release manifest too large" }
            val key = KeyFactory.getInstance("RSA").generatePublic(X509EncodedKeySpec(publicKey))
            val verifier = Signature.getInstance("SHA256withRSA")
            verifier.initVerify(key)
            verifier.update(manifest)
            require(verifier.verify(signature)) { "Untrusted firmware release signature" }
            val parsed = JsonParser.parseString(manifest.toString(Charsets.UTF_8))
            require(parsed.isJsonObject) { "Invalid release manifest" }
            val json = parsed.asJsonObject
            require(listOf("schema", "hardware", "version", "app_version", "image_size", "sha256", "firmware_asset")
                .all { json.has(it) && json.get(it).isJsonPrimitive }) { "Incomplete release manifest" }
            require(json.get("schema").asInt == 1) { "Unsupported release manifest" }
            require(json.get("hardware").asString == HARDWARE) { "Firmware is for a different orb" }
            val version = json.get("version").asString
            val app = json.get("app_version").asString
            FirmwareVersion.parse(version)
            require(app == version) { "Release app and firmware versions must match" }
            val size = json.get("image_size").asInt
            require(size in 1024..MAX_IMAGE) { "Invalid firmware size" }
            val hash = json.get("sha256").asString
            require(Regex("[0-9a-f]{64}").matches(hash)) { "Invalid firmware hash" }
            val asset = json.get("firmware_asset").asString
            require(asset == "statusorb-$version.bin") { "Unexpected firmware asset" }
            return FirmwareRelease(version, app, size, hash, asset)
        }
    }
}

class FirmwareRepository(
    private val publicKey: ByteArray,
    private val fetchOverride: ((String, Int) -> ByteArray)? = null,
) {
    data class Download(val release: FirmwareRelease, val url: String)

    fun latest(): Download {
        val parsed = JsonParser.parseString(get(
            "https://api.github.com/repos/neesel/StatusOrb/releases/tags/StatusOrb-mini", 256 * 1024,
        ).toString(Charsets.UTF_8))
        require(parsed.isJsonObject) { "Invalid GitHub release response" }
        val json = parsed.asJsonObject
        require(listOf("draft", "prerelease", "tag_name", "assets").all { json.has(it) }) { "Incomplete GitHub release" }
        require(listOf("draft", "prerelease", "tag_name").all { json.get(it).isJsonPrimitive } &&
            json.get("assets").isJsonArray && json.getAsJsonArray("assets").all { it.isJsonObject }) {
            "Invalid GitHub release fields"
        }
        require(!json.get("draft").asBoolean && !json.get("prerelease").asBoolean) { "Not a stable release" }
        require(json.get("tag_name").asString == "StatusOrb-mini") { "Unexpected release tag" }
        val assets = json.getAsJsonArray("assets").map { it.asJsonObject }
        fun asset(name: String): String {
            val matches = assets.filter { it.has("name") && it.get("name").isJsonPrimitive && it.get("name").asString == name }
            require(matches.size == 1) { "Release is missing $name" }
            require(matches.single().has("browser_download_url") && matches.single().get("browser_download_url").isJsonPrimitive) {
                "Release asset is missing its download URL"
            }
            val url = matches.single().get("browser_download_url").asString
            require(url == "https://github.com/neesel/StatusOrb/releases/download/StatusOrb-mini/$name") {
                "Unexpected release download location"
            }
            return url
        }
        val release = FirmwareRelease.verify(get(asset("firmware.json"), 8192), get(asset("firmware.sig"), 1024), publicKey)
        return Download(release, asset(release.asset))
    }

    fun download(value: Download): ByteArray =
        get(value.url, value.release.size).also { value.release.verifyImage(it) }

    private fun get(address: String, limit: Int): ByteArray {
        fetchOverride?.let { return it(address, limit) }
        var uri = URI.create(address)
        repeat(6) {
            val host = uri.host.orEmpty()
            require(uri.scheme == "https" && uri.userInfo == null &&
                (host == "api.github.com" || host == "github.com" || host.endsWith(".githubusercontent.com"))) {
                "Untrusted release URL"
            }
            val connection = uri.toURL().openConnection() as HttpURLConnection
            try {
                connection.connectTimeout = 15_000
                connection.readTimeout = 30_000
                connection.instanceFollowRedirects = false
                connection.setRequestProperty("User-Agent", "StatusOrb/${BuildConfig.VERSION_NAME}")
                connection.setRequestProperty("Cache-Control", "no-cache")
                val code = connection.responseCode
                if (code in listOf(301, 302, 303, 307, 308)) {
                    uri = uri.resolve(connection.getHeaderField("Location")
                        ?: throw IOException("Release redirect is missing its location"))
                } else {
                    if (code == 404) throw IOException("No published firmware release found on GitHub")
                    if (code != 200) throw IOException("GitHub firmware request failed (HTTP $code)")
                    if (connection.contentLengthLong > limit) throw IOException("Release download too large")
                    return connection.inputStream.use { input ->
                        val output = ByteArrayOutputStream()
                        val buffer = ByteArray(8192)
                        while (true) {
                            val count = input.read(buffer)
                            if (count < 0) break
                            if (output.size() + count > limit) throw IOException("Release download too large")
                            output.write(buffer, 0, count)
                        }
                        output.toByteArray()
                    }
                }
            } finally {
                connection.disconnect()
            }
        }
        throw IOException("Too many release redirects")
    }
}
