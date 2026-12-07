package com.statusorb.app

import android.content.Context
import android.graphics.Bitmap
import android.os.Handler
import android.os.Looper
import android.util.Log
import com.spotify.android.appremote.api.ConnectionParams
import com.spotify.android.appremote.api.Connector
import com.spotify.android.appremote.api.SpotifyAppRemote
import com.spotify.android.appremote.api.error.CouldNotFindSpotifyApp
import com.spotify.android.appremote.api.error.NotLoggedInException
import com.spotify.android.appremote.api.error.UserNotAuthorizedException
import com.spotify.protocol.client.Subscription
import com.spotify.protocol.types.Image
import com.spotify.protocol.types.ImageUri
import com.spotify.protocol.types.PlayerState

/** Keeps an App Remote connection to the installed Spotify app alive and relays player state. */
class SpotifyController(private val context: Context, private val listener: Listener) {

    interface Listener {
        fun onSpotifyStatus(status: String, connected: Boolean)
        fun onPlayerState(state: PlayerState)
    }

    private val handler = Handler(Looper.getMainLooper())
    private var remote: SpotifyAppRemote? = null
    private var subscription: Subscription<PlayerState>? = null
    private var running = false
    private var connecting = false
    private var generation = 0

    fun start() {
        running = true
        connect()
    }

    fun stop() {
        running = false
        generation++
        connecting = false
        handler.removeCallbacksAndMessages(null)
        subscription?.cancel()
        subscription = null
        remote?.let { SpotifyAppRemote.disconnect(it) }
        remote = null
    }

    fun next() {
        remote?.playerApi?.skipNext()
    }

    /** Resumes when paused, pauses when playing, using Spotify's current state rather than a cached one. */
    fun togglePlayPause() {
        val api = remote?.playerApi ?: return
        api.playerState.setResultCallback { state ->
            if (state.isPaused) api.resume() else api.pause()
        }
    }

    /** Always goes to the previous track (Spotify's own "previous" restarts the song after a few seconds). */
    fun previous() {
        val api = remote?.playerApi ?: return
        api.seekTo(0).setResultCallback { api.skipPrevious() }
    }

    fun loadCover(uri: ImageUri, callback: (Bitmap?) -> Unit) {
        val api = remote?.imagesApi ?: return callback(null)
        api.getImage(uri, Image.Dimension.LARGE)
            .setResultCallback { callback(it) }
            .setErrorCallback {
                Log.w(TAG, "cover load failed", it)
                callback(null)
            }
    }

    private fun connect() {
        if (!running || connecting || remote?.isConnected == true) return
        if (BuildConfig.SPOTIFY_CLIENT_ID.isEmpty()) {
            listener.onSpotifyStatus("Spotify client ID missing", false)
            return
        }
        if (!SpotifyAppRemote.isSpotifyInstalled(context)) {
            listener.onSpotifyStatus("Spotify app not installed", false)
            return
        }
        connecting = true
        val attempt = generation
        listener.onSpotifyStatus("Connecting to Spotify…", false)
        val params = ConnectionParams.Builder(BuildConfig.SPOTIFY_CLIENT_ID)
            .setRedirectUri(BuildConfig.SPOTIFY_REDIRECT_URI)
            .showAuthView(false)
            .build()
        SpotifyAppRemote.connect(context, params, object : Connector.ConnectionListener {
            override fun onConnected(appRemote: SpotifyAppRemote) {
                if (attempt != generation || !running) {
                    SpotifyAppRemote.disconnect(appRemote)
                    return
                }
                connecting = false
                remote = appRemote
                listener.onSpotifyStatus("Spotify connected", true)
                subscription = appRemote.playerApi.subscribeToPlayerState().apply {
                    setEventCallback { if (running && attempt == generation) listener.onPlayerState(it) }
                }
            }

            override fun onFailure(error: Throwable) {
                if (attempt != generation || !running) return
                connecting = false
                subscription = null
                remote = null
                Log.w(TAG, "App Remote failure", error)
                val status = when (error) {
                    is UserNotAuthorizedException -> "Not authorized: tap \"Authorize Spotify\""
                    is NotLoggedInException -> "Log in to the Spotify app"
                    is CouldNotFindSpotifyApp -> "Spotify app not installed"
                    else -> "Spotify disconnected (${error.javaClass.simpleName})"
                }
                listener.onSpotifyStatus(status, false)
                if (running) handler.postDelayed({ connect() }, RETRY_MS)
            }
        })
    }

    companion object {
        private const val TAG = "SpotifyController"
        private const val RETRY_MS = 5_000L
    }
}
