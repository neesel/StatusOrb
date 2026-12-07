package com.statusorb.app

import android.app.Activity
import android.content.Context
import android.net.Uri
import com.microsoft.identity.client.AcquireTokenSilentParameters
import com.microsoft.identity.client.AuthenticationCallback
import com.microsoft.identity.client.IAccount
import com.microsoft.identity.client.IAuthenticationResult
import com.microsoft.identity.client.IPublicClientApplication
import com.microsoft.identity.client.ISingleAccountPublicClientApplication
import com.microsoft.identity.client.PublicClientApplication
import com.microsoft.identity.client.Prompt
import com.microsoft.identity.client.SignInParameters
import com.microsoft.identity.client.exception.MsalException
import com.microsoft.identity.client.exception.MsalUiRequiredException
import kotlinx.coroutines.CancellationException
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.withContext
import org.json.JSONException
import org.json.JSONObject
import java.io.IOException
import java.net.HttpURLConnection
import java.net.URL
import java.time.Instant
import java.time.ZoneId
import java.time.format.DateTimeFormatter

private class GraphHttpException(val statusCode: Int, message: String) : IOException(message)

data class CalendarStatus(
    val initialized: Boolean = false,
    val signingIn: Boolean = false,
    val signedIn: Boolean = false,
    val account: String = "",
    val auto: Boolean = true,
    val busy: Boolean? = null,
    val nextChange: Long? = null,
    val override: Boolean = false,
    val showBooking: Boolean = false,
    val bookingTitle: String? = null,
    val bookingEnd: Long? = null,
    val info: String = "Sign in to sync your availability.",
)

object CalendarController {
    private val scopes = listOf("User.Read", "Calendars.Read")
    private val _status = MutableStateFlow(CalendarStatus())
    val status: StateFlow<CalendarStatus> = _status
    private lateinit var preferences: android.content.SharedPreferences
    private var app: ISingleAccountPublicClientApplication? = null
    private var initializing = false
    private var generation = 0
    private var items: List<CalendarEvent>? = null
    private var overrideStatus: Boolean? = null

    fun initialize(context: Context) {
        if (initializing || app != null) return
        initializing = true
        preferences = context.applicationContext.getSharedPreferences("calendar", Context.MODE_PRIVATE)
        overrideStatus = if (preferences.contains("override")) preferences.getBoolean("override", false) else null
        _status.update { it.copy(
            auto = preferences.getBoolean("auto", true),
            showBooking = preferences.getBoolean("show_booking", false),
        ) }
        PublicClientApplication.createSingleAccountPublicClientApplication(
            context.applicationContext, R.raw.msal_config,
            object : IPublicClientApplication.ISingleAccountApplicationCreatedListener {
                override fun onCreated(application: ISingleAccountPublicClientApplication) {
                    app = application
                    initializing = false
                    application.getCurrentAccountAsync(object : ISingleAccountPublicClientApplication.CurrentAccountCallback {
                        override fun onAccountLoaded(activeAccount: IAccount?) {
                            setAccount(activeAccount)
                        }
                        override fun onAccountChanged(priorAccount: IAccount?, currentAccount: IAccount?) {
                            if (priorAccount?.id != currentAccount?.id) {
                                generation++
                                items = null
                                clearOverride()
                            }
                            setAccount(currentAccount)
                        }
                        override fun onError(exception: MsalException) {
                            _status.update { it.copy(initialized = true, info = "Microsoft account: ${exception.message}") }
                        }
                    })
                }
                override fun onError(exception: MsalException) {
                    initializing = false
                    _status.update { it.copy(initialized = true, info = "Microsoft sign-in unavailable: ${exception.message}") }
                }
            },
        )
    }

    private fun setAccount(account: IAccount?) {
        _status.update {
            it.copy(
                initialized = true, signedIn = account != null, account = account?.username.orEmpty(),
                busy = null, nextChange = null, bookingTitle = null, bookingEnd = null, override = overrideStatus != null,
                info = if (account == null) "Sign in to sync your availability." else "Start the bridge to sync your calendar.",
            )
        }
    }

    fun signIn(activity: Activity) {
        val client = app
        if (client == null) {
            _status.update { it.copy(info = "Microsoft sign-in is unavailable. Restart the app to retry.") }
            return
        }
        if (_status.value.signingIn || _status.value.signedIn) return
        _status.update { it.copy(signingIn = true, info = "Signing in…") }
        client.signIn(
            SignInParameters.builder().withActivity(activity).withScopes(scopes)
                .withPrompt(Prompt.SELECT_ACCOUNT)
                .withCallback(object : AuthenticationCallback {
                    override fun onSuccess(result: IAuthenticationResult) {
                        generation++
                        items = null
                        clearOverride()
                        setAccount(result.account)
                        _status.update { it.copy(signingIn = false) }
                    }
                    override fun onError(exception: MsalException) {
                        _status.update { it.copy(signingIn = false, info = "Microsoft sign-in failed: ${exception.message}") }
                    }
                    override fun onCancel() {
                        _status.update { it.copy(signingIn = false, info = "Microsoft sign-in cancelled.") }
                    }
                }).build(),
        )
    }

    fun signOut() {
        val client = app ?: return
        if (_status.value.signingIn) return
        generation++
        items = null
        _status.update { it.copy(signingIn = true, busy = null, nextChange = null,
            bookingTitle = null, bookingEnd = null, info = "Signing out…") }
        client.signOut(object : ISingleAccountPublicClientApplication.SignOutCallback {
            override fun onSignOut() {
                clearOverride()
                setAccount(null)
                _status.update { it.copy(signingIn = false) }
            }
            override fun onError(exception: MsalException) {
                _status.update { it.copy(signingIn = false, info = "Microsoft sign-out failed: ${exception.message}") }
            }
        })
    }

    fun setAuto(enabled: Boolean) {
        preferences.edit().putBoolean("auto", enabled).apply()
        _status.update { it.copy(auto = enabled) }
    }

    fun setShowBooking(enabled: Boolean) {
        preferences.edit().putBoolean("show_booking", enabled).apply()
        _status.update { it.copy(showBooking = enabled) }
    }

    fun manualOverride(color: String) {
        val s = _status.value
        val busy = s.busy ?: return
        if (!s.auto || !s.signedIn || color == if (busy) "red" else "green") return
        overrideStatus = busy
        preferences.edit().putBoolean("override", busy).apply()
        _status.update { it.copy(override = true) }
    }

    fun resume() {
        clearOverride()
        _status.update { it.copy(override = false) }
    }

    fun bridgeStopped() {
        generation++
        items = null
        _status.update {
            it.copy(
                busy = null, nextChange = null, bookingTitle = null, bookingEnd = null,
                info = if (it.signedIn) "Start the bridge to sync your calendar." else it.info,
            )
        }
    }

    private fun clearOverride() {
        overrideStatus = null
        if (::preferences.isInitialized) preferences.edit().remove("override").apply()
    }

    suspend fun refresh() {
        val client = app ?: return
        val session = generation
        try {
            val result = withContext(Dispatchers.IO) {
                val account = client.currentAccount.currentAccount
                    ?: throw IOException("Microsoft account no longer available; sign out and sign in again")
                fun token(force: Boolean): String {
                    val parameters = AcquireTokenSilentParameters.Builder()
                        .withScopes(scopes).fromAuthority("https://login.microsoftonline.com/common")
                        .forAccount(account)
                        .forceRefresh(force).build()
                    return client.acquireTokenSilent(parameters).accessToken
                }
                try {
                    loadEvents(token(false))
                } catch (e: GraphHttpException) {
                    if (e.statusCode != 401) throw e
                    loadEvents(token(true))
                }
            }
            if (session != generation || !_status.value.signedIn) return
            items = result
            evaluate()
        } catch (e: CancellationException) {
            throw e
        } catch (e: Exception) {
            if (session != generation) return
            items = null
            val message = if (e is MsalUiRequiredException) "Sign out and sign in again." else e.message ?: e.javaClass.simpleName
            _status.update { it.copy(busy = null, nextChange = null, bookingTitle = null,
                bookingEnd = null, info = "Calendar unavailable: $message") }
        }
    }

    private fun loadEvents(token: String): List<CalendarEvent> {
        val now = Instant.now()
        var url: String? = Uri.parse("https://graph.microsoft.com/v1.0/me/calendarView").buildUpon()
            .appendQueryParameter("startDateTime", now.minusSeconds(3600).toString())
            .appendQueryParameter("endDateTime", now.plusSeconds(86400).toString())
            .appendQueryParameter("\$select", "subject,start,end,showAs,isCancelled")
            .appendQueryParameter("\$orderby", "start/dateTime")
            .appendQueryParameter("\$top", "100")
            .build().toString()
        val events = mutableListOf<CalendarEvent>()
        while (url != null) {
            val uri = Uri.parse(url)
            if (uri.scheme != "https" || uri.host != "graph.microsoft.com" || uri.port != -1) {
                throw IOException("Invalid calendar continuation URL")
            }
            val connection = URL(url).openConnection() as HttpURLConnection
            val result = try {
                connection.connectTimeout = 10000
                connection.readTimeout = 30000
                connection.instanceFollowRedirects = false
                connection.setRequestProperty("Authorization", "Bearer $token")
                connection.setRequestProperty("Prefer", "outlook.timezone=\"UTC\"")
                val code = connection.responseCode
                if (code !in 200..299) {
                    val body = connection.errorStream?.bufferedReader()?.use { it.readText() }
                    val error = if (!body.isNullOrBlank()) {
                        try {
                            JSONObject(body).optJSONObject("error")
                        } catch (e: JSONException) {
                            null
                        }
                    } else null
                    val detail = error?.optString("message")?.takeIf { it.isNotBlank() }
                    val requestId = connection.getHeaderField("request-id")
                    throw GraphHttpException(code, "HTTP $code${detail?.let { ": $it" }.orEmpty()}${requestId?.let { " (request ID: $it)" }.orEmpty()}")
                }
                JSONObject(connection.inputStream.bufferedReader().use { it.readText() })
            } finally {
                connection.disconnect()
            }
            val values = result.getJSONArray("value")
            for (i in 0 until values.length()) {
                val event = values.getJSONObject(i)
                if (event.optBoolean("isCancelled")) continue
                fun timestamp(name: String): Long {
                    val date = event.getJSONObject(name).getString("dateTime")
                    return Instant.parse(if (date.endsWith("Z") || Regex("[+-]\\d\\d:\\d\\d$").containsMatchIn(date)) date else "${date}Z").toEpochMilli()
                }
                val start = timestamp("start")
                val end = timestamp("end")
                if (end <= start) throw IOException("Invalid calendar event time")
                events += CalendarEvent(start, end, event.optString("showAs").lowercase() in setOf("busy", "oof"), event.optString("subject"))
            }
            url = result.optString("@odata.nextLink").takeIf { it.isNotEmpty() }
        }
        return events
    }

    fun evaluate() {
        val events = items ?: return
        val now = System.currentTimeMillis()
        val availability = CalendarAvailability.calculate(events, now)
        val busy = availability.busy
        val next = availability.nextChange
        if (overrideStatus != null && overrideStatus != busy) clearOverride()
        val formatter = DateTimeFormatter.ofPattern("HH:mm").withZone(ZoneId.systemDefault())
        val relevant = availability.relevant
        val info = buildString {
            if (next != null) append("Next colour change ${formatter.format(Instant.ofEpochMilli(next))}.")
            else append("No colour change in the next 24 hours.")
            if (relevant != null) {
                append(if (relevant.start <= now) " Current: " else " Next: ")
                append(relevant.subject.ifBlank { "Calendar event" })
                append(" (${formatter.format(Instant.ofEpochMilli(relevant.start))}–${formatter.format(Instant.ofEpochMilli(relevant.end))}).")
            }
        }
        _status.update { it.copy(
            busy = busy, nextChange = next, override = overrideStatus != null, info = info,
            bookingTitle = availability.booking?.subject?.ifBlank { "Calendar event" },
            bookingEnd = availability.booking?.end,
        ) }
    }
}
