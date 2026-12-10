import java.util.Properties

plugins {
    alias(libs.plugins.android.application)
}

// Spotify client ID / redirect URI: set in local.properties (preferred) or gradle.properties.
val localProps = Properties().apply {
    val f = rootProject.file("local.properties")
    val fSub = rootProject.file("android/local.properties")
    if (f.exists()) f.inputStream().use { load(it) }
    else if (fSub.exists()) fSub.inputStream().use { load(it) }
}
fun prop(name: String, default: String): String =
    localProps.getProperty(name) ?: (project.findProperty(name) as String?) ?: default

val spotifyClientId = prop("spotify.clientId", "")
val redirectScheme = prop("spotify.redirectScheme", "statusorb")
val redirectHost = prop("spotify.redirectHost", "callback")

android {
    namespace = "com.statusorb.app"
    compileSdk = 35

    defaultConfig {
        manifestPlaceholders += mapOf()
        applicationId = "com.statusorb.app"
        minSdk = 26
        targetSdk = 35
        versionCode = 10107
        versionName = "1.1.8"

        buildConfigField("String", "SPOTIFY_CLIENT_ID", "\"$spotifyClientId\"")
        buildConfigField("String", "SPOTIFY_REDIRECT_URI", "\"$redirectScheme://$redirectHost\"")
        manifestPlaceholders["redirectSchemeName"] = redirectScheme
        manifestPlaceholders["redirectHostName"] = redirectHost
    }

    buildFeatures {
        buildConfig = true
    }

    buildTypes {
        release {
            isMinifyEnabled = false
        }
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
}

dependencies {
    implementation(files("libs/spotify-app-remote-release-0.8.0.aar"))
    implementation(libs.gson) // required by App Remote's default JSON mapper
    implementation(libs.spotify.auth)
    implementation(libs.msal)

    implementation(libs.androidx.core.ktx)
    implementation(libs.androidx.appcompat)
    implementation(libs.material)
    implementation(libs.androidx.lifecycle.service)
    implementation(libs.androidx.lifecycle.runtime.ktx)
    implementation(libs.kotlinx.coroutines.android)
    testImplementation("junit:junit:4.13.2")
}
