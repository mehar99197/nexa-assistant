package org.nexa.phone;

import android.app.PendingIntent;
import android.content.Intent;
import android.os.Build;
import android.service.quicksettings.Tile;
import android.service.quicksettings.TileService;
import android.util.Log;

/**
 * 1-tap Android Quick Settings tile ("Nexa Assistant") to wake Nexa over any app.
 */
public class NexaAssistTileService extends TileService {
    private static final String TAG = "NexaAssistTile";

    @Override
    public void onStartListening() {
        super.onStartListening();
        Tile tile = getQsTile();
        if (tile != null) {
            tile.setLabel(getString(R.string.nexa_tile_label));
            tile.setState(NexaWakeService.isRunning() ? Tile.STATE_ACTIVE : Tile.STATE_INACTIVE);
            tile.updateTile();
        }
    }

    @Override
    public void onClick() {
        super.onClick();
        NexaNativeBridge.setAppContext(getApplicationContext());
        Intent intent = new Intent(this, NexaActivity.class);
        intent.setAction(Intent.ACTION_ASSIST);
        intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_SINGLE_TOP);
        intent.putExtra(NexaActivity.EXTRA_ASSIST_WAKE, true);
        intent.putExtra(NexaActivity.EXTRA_OPEN_MODE, "assistant");

        try {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.UPSIDE_DOWN_CAKE) {
                PendingIntent pi = PendingIntent.getActivity(
                        this, 3001, intent,
                        PendingIntent.FLAG_UPDATE_CURRENT | PendingIntent.FLAG_IMMUTABLE);
                startActivityAndCollapse(pi);
            } else {
                startActivityLegacy(intent);
            }
        } catch (Throwable t) {
            Log.w(TAG, "Quick Settings tile launch failed: " + t.getMessage());
        }
    }

    @SuppressWarnings("deprecation")
    private void startActivityLegacy(Intent intent) {
        startActivityAndCollapse(intent);
    }
}
