/* Copyright 2027 The LionRemote authors
 *
 * This is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

package io.github.cnmoro.lionremote.session

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.Context
import android.content.Intent
import android.content.pm.ServiceInfo
import android.os.IBinder
import io.github.cnmoro.lionremote.R

/**
 * Only says that we are still doing something. Without it Android closes our connections a few
 * seconds after another app is opened, which could be the one to choose a file in.
 */
class KeepAlive : Service() {
    override fun onBind(intent: Intent?): IBinder? = null

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        val manager = getSystemService(NotificationManager::class.java)
        manager.createNotificationChannel(NotificationChannel(
            CHANNEL, getString(R.string.connections), NotificationManager.IMPORTANCE_LOW))
        val open = PendingIntent.getActivity(
            this, 0, Intent(this, SessionActivity::class.java)
                .putExtra(SessionActivity.CONNECTION, intent?.getStringExtra(ID))
                .addFlags(Intent.FLAG_ACTIVITY_SINGLE_TOP or Intent.FLAG_ACTIVITY_CLEAR_TOP or
                          Intent.FLAG_ACTIVITY_NEW_TASK),
            PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT)
        startForeground(1, Notification.Builder(this, CHANNEL)
            .setSmallIcon(R.drawable.ic_notification)
            .setContentTitle(getString(R.string.connected_to, intent?.getStringExtra(TITLE) ?: ""))
            .setContentIntent(open)
            .setOngoing(true)
            .build(), ServiceInfo.FOREGROUND_SERVICE_TYPE_DATA_SYNC)
        if (wanted) running = this else stopSelf()
        return START_NOT_STICKY
    }

    override fun onDestroy() {
        super.onDestroy()
        running = null
    }

    // Android only allows so many hours a day of this
    override fun onTimeout(startId: Int, type: Int) = stopSelf()

    companion object {
        private const val CHANNEL = "session"
        private const val ID = "id"
        private const val TITLE = "title"

        // Android punishes stopping it from outside before it is in the foreground
        private var wanted = false
        private var running: KeepAlive? = null

        fun start(context: Context, id: String, title: String) {
            wanted = true
            try {
                context.startForegroundService(Intent(context, KeepAlive::class.java)
                    .putExtra(ID, id).putExtra(TITLE, title))
            } catch (e: IllegalStateException) {
                // Not allowed right now. Then there is a new connection after coming back.
            }
        }

        fun stop() {
            wanted = false
            running?.stopSelf()
        }
    }
}
