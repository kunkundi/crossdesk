package cn.crossdesk.mobile;

import android.content.Context;
import android.content.SharedPreferences;
import android.util.Log;
import org.json.JSONArray;
import org.json.JSONObject;
import java.nio.charset.StandardCharsets;
import java.util.HashSet;
import java.util.Locale;
import java.util.regex.Pattern;

/** Successful selections, scoped to the signaling server, device and native screen. */
final class RemoteResolutionStore {
    private static final Pattern MAC_KEY = Pattern.compile(
            "[1-9][0-9]{0,9}\\|[0-9a-fA-F]{8}(?:-[0-9a-fA-F]{4}){3}-[0-9a-fA-F]{12}");
    static boolean matches(String saved, String current) {
        if (saved.equals(current)) return true;
        if (current.startsWith("CrossDeskMac/Instance/")) return current.equals("CrossDeskMac/Instance/" + saved);
        return current.length() == 36 && saved.endsWith(current) && MAC_KEY.matcher(saved).matches()
                && Long.parseLong(saved.substring(0, saved.indexOf('|'))) <= 0xffffffffL;
    }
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
        if (remote.isEmpty()) return 0;
        String prefix = key(host, port, remote) + display.scalePrefix;
        String name = prefix + display.preferenceKey;
        if (display.key.equals(display.preferenceKey) || preferences.contains(name)) return preferences.getInt(name, 0);
        if (preferences.contains(prefix + display.key)) return preferences.getInt(prefix + display.key, 0);
        Integer legacy = null;
        for (var entry : preferences.getAll().entrySet()) {
            String saved = entry.getKey();
            if (!saved.startsWith(prefix) || !matches(saved.substring(prefix.length()), display.preferenceKey)
                    || !(entry.getValue() instanceof Integer percent)) continue;
            if (legacy != null && !legacy.equals(percent)) return 0;
            legacy = percent;
        }
        return legacy == null ? 0 : legacy;
    }
    void rememberScale(String host, int port, String remote, RemoteDisplayResolutions.Display display) {
        if (remote.isEmpty() || !display.scaleOptions.contains(display.scalePercent)) return;
        String prefix = key(host, port, remote) + display.scalePrefix;
        preferences.edit().putInt(prefix + display.preferenceKey, display.scalePercent).apply();
    }
    synchronized void remember(String host,int port,String remote,RemoteDisplayResolutions.Display display,boolean follow) {
        if(remote.isEmpty()||display==null)return;
        try {
            JSONArray saved=load(host,port,remote),updated=new JSONArray();
            for(int i=0;i<saved.length();i++) {
                JSONObject value=saved.getJSONObject(i);
                if(!matches(value.getString("display_key"), display.preferenceKey))updated.put(value);
            }
            if(updated.length()>=32)updated.remove(0);
            JSONObject entry=preference(display.preferenceKey, display.current, display.pixelSize);
            if(follow)entry.put("follow",true);
            updated.put(entry);
            String device = key(host, port, remote);
            SharedPreferences.Editor editor = preferences.edit().putString(device, updated.toString());
            // A fixed macOS mode also selects the backing density.
            // Zero also prevents a legacy DPI entry from overriding the new mode.
            if (!follow && display.pixelSize != null) editor.putInt(device + ".dpi.physical." + display.preferenceKey, 0);
            editor.apply();
        } catch(Exception error) { Log.w("CrossDesk","Could not save remote display resolution",error); }
    }
}
