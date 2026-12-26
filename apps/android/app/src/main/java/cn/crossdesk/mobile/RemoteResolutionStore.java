package cn.crossdesk.mobile;

import android.content.Context;
import android.content.SharedPreferences;
import android.util.Log;
import org.json.JSONArray;
import org.json.JSONObject;
import java.nio.charset.StandardCharsets;
import java.util.HashSet;
import java.util.Locale;

/** Successful selections, scoped to the signaling server, device and native screen. */
final class RemoteResolutionStore {
    private final SharedPreferences preferences;
    RemoteResolutionStore(Context context) {
        preferences=context.getSharedPreferences("remote_display_resolutions",Context.MODE_PRIVATE);
    }
    private String key(String host,int port,String remote) {
        return new JSONArray().put(host.trim().toLowerCase(Locale.ROOT)).put(port).put(remote).toString();
    }
    private static boolean validKey(String key) {
        return !key.isEmpty()&&key.getBytes(StandardCharsets.UTF_8).length<=1024&&key.indexOf('\0')<0;
    }
    private static JSONObject preference(String key, RemoteDisplayResolutions.Mode mode,
                                         RemoteDisplayResolutions.Mode pixels) throws Exception {
        JSONObject value = new JSONObject().put("display_key",key).put("width",mode.width).put("height",mode.height);
        if (pixels != null)
            value.put("pixel_size",new JSONObject().put("width",pixels.width).put("height",pixels.height));
        return value;
    }
    synchronized JSONArray load(String host,int port,String remote) {
        if(remote.isEmpty())return new JSONArray();
        try {
            String text=preferences.getString(key(host,port,remote),"[]");
            if(text==null||text.length()>65536)return new JSONArray();
            JSONArray values=new JSONArray(text);
            if(values.length()>32)return new JSONArray();
            HashSet<String> keys=new HashSet<>();
            JSONArray result=new JSONArray();
            for(int i=0;i<values.length();i++) {
                JSONObject value=values.getJSONObject(i);
                Object identity=value.get("display_key");
                if(!(identity instanceof String)||!validKey((String)identity)||!keys.add((String)identity))return new JSONArray();
                JSONObject item=preference((String)identity, RemoteDisplayResolutions.mode(value), RemoteDisplayResolutions.pixelSize(value));
                if(value.optBoolean("follow"))item.put("follow",true);
                result.put(item);
            }
            return result;
        } catch(Exception ignored) { return new JSONArray(); }
    }
    synchronized JSONArray fixed(String host,int port,String remote,java.util.Set<String> following) {
        JSONArray saved=load(host,port,remote),fixed=new JSONArray();
        for(int i=0;i<saved.length();i++) {
            JSONObject entry=saved.optJSONObject(i);
            if(entry.optBoolean("follow"))following.add(entry.optString("display_key"));
            else fixed.put(entry);
        }
        return fixed;
    }
    int scale(String host, int port, String remote, RemoteDisplayResolutions.Display display) {
        return remote.isEmpty() ? 0 : preferences.getInt(key(host, port, remote) + display.scaleKey, 0);
    }
    void rememberScale(String host, int port, String remote, RemoteDisplayResolutions.Display display) {
        if (remote.isEmpty() || !display.scaleOptions.contains(display.scalePercent)) return;
        preferences.edit().putInt(key(host, port, remote) + display.scaleKey, display.scalePercent).apply();
    }
    synchronized void remember(String host,int port,String remote,RemoteDisplayResolutions.Display display,boolean follow) {
        if(remote.isEmpty()||display==null)return;
        try {
            JSONArray saved=load(host,port,remote),updated=new JSONArray();
            for(int i=0;i<saved.length();i++) {
                JSONObject value=saved.getJSONObject(i);
                if(!display.key.equals(value.getString("display_key")))updated.put(value);
            }
            if(updated.length()>=32)updated.remove(0);
            JSONObject entry=preference(display.key, display.current, display.pixelSize);
            if(follow)entry.put("follow",true);
            updated.put(entry);
            String device = key(host, port, remote);
            SharedPreferences.Editor editor = preferences.edit().putString(device, updated.toString());
            // A fixed macOS mode also selects the backing density.
            if (!follow && display.pixelSize != null) editor.remove(device + ".dpi.physical." + display.key);
            editor.apply();
        } catch(Exception error) { Log.w("CrossDesk","Could not save remote display resolution",error); }
    }
}
