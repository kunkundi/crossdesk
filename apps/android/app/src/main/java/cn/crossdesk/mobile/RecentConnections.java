package cn.crossdesk.mobile;

import android.content.Context;
import android.content.SharedPreferences;
import org.json.JSONArray;
import org.json.JSONException;
import org.json.JSONObject;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.util.Locale;
import java.util.Set;
import java.util.TreeSet;

/** History and encrypted passwords are isolated by server; history never contains secrets. */
final class RecentConnections {
    private final SharedPreferences preferences;
    private final SecretStore secrets;
    private final Context context;
    RecentConnections(Context context){this.context=context.getApplicationContext();preferences=context.getSharedPreferences("settings",Context.MODE_PRIVATE);secrets=new SecretStore(context);}
    private String key(String server){return "recentList:"+server;}
    private String credential(String server,String id){return "remote-password:"+server+":"+id;}
    static final String PENDING_UNLOCK = "pending:";
    static String unlockKey(String server, String id) {
        return "windows-unlock-v1:" + storageKey(server, id);
    }
    static String microphoneKey(String server, String id) {
        return "microphone:" + storageKey(server.toLowerCase(Locale.ROOT), id);
    }
    static String storageKey(String server, String id) {
        byte[] scope = new JSONArray().put(server).put(id).toString().getBytes(StandardCharsets.UTF_8);
        try {
            byte[] hash = MessageDigest.getInstance("SHA-256").digest(scope);
            StringBuilder key = new StringBuilder(64);
            for (byte b : hash) key.append(String.format(Locale.ROOT, "%02x", b & 255));
            return key.toString();
        } catch (java.security.NoSuchAlgorithmException error) {
            throw new IllegalStateException(error);
        }
    }
    SharedPreferences deviceProfile(String server, String id) {
        String key = storageKey(server.toLowerCase(Locale.ROOT), id);
        return context.getSharedPreferences("session-profile-" + key, Context.MODE_PRIVATE);
    }
    JSONArray list(String server){
        try {
            if(!preferences.contains(key(server))){
                String legacy=preferences.getString("recent:"+server,"");
                if(!legacy.isEmpty())return new JSONArray().put(new JSONObject().put("id",legacy).put("name",legacy));
            }
            return new JSONArray(preferences.getString(key(server),"[]"));
        }
        catch(org.json.JSONException error){return new JSONArray();}
    }
    static boolean canUseSavedPassword(JSONObject item) {
        return item != null && item.optBoolean("remember") && !item.optBoolean("savedPasswordRejected");
    }
    boolean rejectSavedPassword(String server, String id) {
        JSONArray records = list(server);
        JSONObject item = find(records, id);
        if (!canUseSavedPassword(item)) return true;
        try {
            item.put("savedPasswordRejected", true);
        } catch (JSONException error) {
            return false;
        }
        return preferences.edit().putString(key(server), records.toString()).commit();
    }
    static String fingerprint(JSONObject item) {
        String key=item==null?"":item.optString("spki");
        return key.matches("[0-9a-f]{64}")?key:"";
    }
    private String boundCredential(String server,String id,String ref) {
        return credential(server,id)+":domain-v1:"+ref;
    }
    String password(String server, JSONObject item) throws Exception {
        if (!canUseSavedPassword(item)) return "";
        String id = item.getString("id");
        if(!id.contains(":") || !NativeSession.isDomainEndpoint(id)) return secrets.get(credential(server,id));
        if(item.optString("credentialRef").isEmpty())return "";
        String key=fingerprint(item);
        String value=secrets.get(boundCredential(server,id,item.getString("credentialRef")));
        return !key.isEmpty() && value.startsWith(key+":") && value.substring(65).matches("[A-Za-z0-9]{6}")
            ? value.substring(65) : "";
    }
    private void removeBound(String server,JSONObject item) {
        String ref=item.optString("credentialRef");
        if(!ref.isEmpty())secrets.remove(boundCredential(server,item.optString("id"),ref));
    }
    static boolean supportsWindowsUnlock(JSONObject item) {
        String platform = item.optString("platform");
        return platform.isEmpty() || platform.equals("unknown") || platform.equals("windows");
    }

    String editPassword(String server, String id, boolean lock, String password, boolean blank) {
        JSONArray records = list(server);
        JSONObject item = find(records, id);
        if (item == null) return L10n.tr("保存失败，请重试");
        try {
            if (lock) {
                if (!supportsWindowsUnlock(item) || (blank && !"windows".equals(item.optString("platform"))) ||
                        !validUnlockPassword(password, blank)) return L10n.tr("无法提交 Windows 密码。");
                String key = unlockKey(server, id);
                String previous = secrets.get(key);
                int separator = previous.indexOf(':');
                String target = separator < 0 ? "" : previous.substring(0, separator);
                // Only reuse an existing account binding. A blank choice always needs confirmation.
                String prefix = !blank && target.matches("CrossDesk/WindowsUnlock/viewer/[0-9a-f]{64}")
                        ? target + ":" : PENDING_UNLOCK;
                secrets.put(key, prefix + (blank ? "B" : "P" + password));
            } else {
                boolean direct = id.contains(":");
                if (direct && !password.matches("[A-Za-z0-9]{6}"))
                    return L10n.tr("访问密码必须为 6 位英文字母或数字，区分大小写。");
                if (blank || !password.matches("[A-Za-z0-9]{1,6}"))
                    return L10n.tr("请输入 1–6 位英文字母或数字密码");
                if (direct && NativeSession.isDomainEndpoint(id)) {
                    String pin = item.optString("spki"), ref = item.optString("credentialRef");
                    if (ref.isEmpty() || !pin.matches("[0-9a-f]{64}"))
                        return L10n.tr("请先通过此域名连接并勾选「保存密码」，以确认设备身份。");
                    secrets.put(boundCredential(server, id, ref), pin + ":" + password);
                } else {
                    secrets.put(credential(server, id), password);
                }
                if (!canUseSavedPassword(item)) {
                    item.put("remember", true);
                    item.remove("savedPasswordRejected");
                    if (!preferences.edit().putString(key(server), records.toString()).commit())
                        return L10n.tr("保存失败，请重试");
                }
            }
            return "";
        } catch (Exception error) {
            return L10n.tr("无法保存密码，请检查系统凭据库后重试。");
        }
    }

    static boolean validUnlockPassword(String password, boolean blank) {
        if (blank != password.isEmpty() || password.indexOf('\0') >= 0) return false;
        byte[] bytes = password.getBytes(StandardCharsets.UTF_8);
        java.util.Arrays.fill(bytes, (byte) 0);
        return bytes.length <= 1024;
    }
    JSONObject find(String server,String id){return find(list(server),id);}
    boolean contains(String server,String id){return find(server,id) != null;}
    static String displayName(JSONObject item) {
        String alias = item.optString("alias");
        return alias.isEmpty() ? item.optString("name", item.optString("id")) : alias;
    }
    static Set<String> groups(JSONObject item) {
        Set<String> names = new TreeSet<>();
        JSONArray groups = item.optJSONArray("groups");
        if (groups == null) return names;
        for (int i = 0; i < groups.length(); i++) {
            String name = groups.optString(i).trim();
            if (!name.isEmpty()) names.add(name);
        }
        return names;
    }
    static Set<String> availableGroups(JSONArray records) {
        Set<String> names = new TreeSet<>();
        for (int i = 0; i < records.length(); i++) {
            JSONObject item = records.optJSONObject(i);
            if (item != null) names.addAll(groups(item));
        }
        return names;
    }
    private JSONObject find(JSONArray records, String id) {
        for (int i = 0; i < records.length(); i++) {
            JSONObject item = records.optJSONObject(i);
            if (item != null && id.equals(item.optString("id"))) return item;
        }
        return null;
    }
    boolean deleteGroup(String server, String name) {
        if (name.isEmpty()) return true;
        JSONArray records = list(server);
        boolean changed = false;
        for (int i = 0; i < records.length(); i++) {
            JSONObject item = records.optJSONObject(i);
            if (item == null) continue;
            JSONArray groups = item.optJSONArray("groups");
            if (groups == null) continue;
            for (int j = groups.length() - 1; j >= 0; j--) {
                if (name.equals(groups.optString(j).trim())) {
                    groups.remove(j);
                    changed = true;
                }
            }
        }
        return !changed || preferences.edit().putString(key(server), records.toString()).commit();
    }

    void edit(String server, String id, String alias, Set<String> groups) {
        JSONArray records = list(server);
        JSONObject item = find(records, id);
        if (item == null) return;
        try {
            if (alias != null) item.put("alias", alias.trim());
            if (groups != null) item.put("groups", new JSONArray(groups));
        } catch (JSONException error) {
            throw new IllegalStateException(error);
        }
        preferences.edit().putString(key(server), records.toString()).apply();
    }
    void save(String server,String id,String name,String platform,boolean remember,String password)throws Exception{
        save(server,id,name,platform,remember,password,"");
    }
    void save(String server,String id,String name,String platform,boolean remember,String password,String pin)throws Exception{
        if(remember&&password.isEmpty())throw new IllegalArgumentException("Cannot remember an empty password");
        boolean domain=id.contains(":") && NativeSession.isDomainEndpoint(id);
        if(domain && remember && !pin.matches("[0-9a-f]{64}"))throw new IllegalStateException("Missing peer key");
        if(!domain){if(remember)secrets.put(credential(server,id),password);else secrets.remove(credential(server,id));}
        JSONArray old = list(server);
        JSONObject item = find(old, id);
        if (item == null) item = new JSONObject().put("id", id).put("name", id);
        String oldRef=item.optString("credentialRef");
        String newRef = "";
        if (domain && remember) {
            newRef = java.util.UUID.randomUUID().toString();
            secrets.put(boundCredential(server, id, newRef), pin + ":" + password);
            item.put("credentialRef", newRef).put("spki", pin);
        } else {
            item.remove("credentialRef");
            item.remove("spki");
        }
        if (!name.isEmpty() && !name.equals(id)) item.put("name", name);
        item.put("platform", platform).put("remember", remember);
        item.remove("savedPasswordRejected");
        JSONArray result = new JSONArray().put(item);
        for (int i = 0; i < old.length() && result.length() < 20; i++) {
            JSONObject entry = old.optJSONObject(i);
            if (entry != null && !id.equals(entry.optString("id"))) result.put(entry);
        }
        if (!preferences.edit().putString(key(server), result.toString()).commit()) {
            if (!newRef.isEmpty()) secrets.remove(boundCredential(server, id, newRef));
            throw new IllegalStateException("Cannot save recent connection");
        }
        if (!remember) secrets.remove(unlockKey(server, id));
        if (!oldRef.isEmpty()) secrets.remove(boundCredential(server, id, oldRef));
        for (int i = 0; i < old.length(); i++) {
            JSONObject dropped = old.optJSONObject(i);
            if (dropped != null && find(result, dropped.optString("id")) == null) {
                removeBound(server, dropped);
                secrets.remove(unlockKey(server, dropped.optString("id")));
                RemotePreviewStore.get(context).remove(server, dropped.optString("id"));
            }
        }
    }
    void wakeProfile(String server, String id, JSONObject value, boolean learned) {
        JSONArray all = list(server);
        JSONObject item = find(all, id);
        if (item == null || value == null) return;
        try {
            if (learned && !item.optString("wakeMac").isEmpty()) return;
            item.put("wakeMac", value.optString("mac")).put("wakeIp", value.optString("ip"));
            if (!learned) item.put("wakeProxy", value.optString("proxy"));
        } catch (JSONException ignored) { return; }
        preferences.edit().putString(key(server), all.toString()).apply();
    }
    void metadata(String server,String id,String name,String platform){
        JSONArray all=list(server);
        JSONObject item = find(all, id);
        if (item == null) return;
        try {
            if (!name.trim().isEmpty()) item.put("name", name.trim());
            item.put("platform", platform);
        } catch (JSONException ignored) { return; }
        preferences.edit().putString(key(server),all.toString()).apply();
    }
    void delete(String server,String id){
        JSONArray result=new JSONArray(),old=list(server);for(int i=0;i<old.length();i++){JSONObject entry=old.optJSONObject(i);if(entry!=null&&!id.equals(entry.optString("id")))result.put(entry);}
        if(!preferences.edit().putString(key(server),result.toString()).remove(microphoneKey(server, id)).commit())return;
        JSONObject removed=find(old,id);if(removed!=null)removeBound(server,removed);
        secrets.remove(credential(server,id));
        secrets.remove(unlockKey(server, id));
        deviceProfile(server, id).edit().clear().apply();
        RemotePreviewStore.get(context).remove(server,id);
    }
}
