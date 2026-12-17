package cn.crossdesk.mobile;

import android.content.SharedPreferences;
import java.util.HashMap;
import java.util.Map;
import org.json.JSONObject;

/** Per-session requests and acknowledgements for the remote video settings. */
final class RemoteVideoSettings {
    private static final int UNSET_QUALITY = -1;
    static final String DEFAULT_QUALITY = "defaultVideoQuality";
    static final String DEFAULT_FRAME_RATE = "defaultVideoFrameRate";
    static final int SAVE_QUALITY = 1, SAVE_FRAME_RATE = 2;

    static boolean validFrameRate(long rate) {
        return rate == 30 || rate == 60 || rate == 120 || rate == 144;
    }
    static final class Values {
        final int quality, frameRate;
        Values(int quality, int frameRate) { this.quality = quality; this.frameRate = frameRate; }
        boolean valid() { return quality >= 0 && quality <= 2 && validFrameRate(frameRate); }
        JSONObject status(long requestId,boolean accepted){
            try{return new JSONObject().put("type",12).put("video_settings",new JSONObject().put("quality",quality).put("frame_rate",frameRate).put("preference",2).put("request_id",requestId).put("accepted",accepted));}
            catch(org.json.JSONException impossible){throw new IllegalStateException(impossible);}
        }
    }
    boolean supported,highFrameRate,pending,failed;
    Values selection,applied;
    // Until the first acknowledgement, applied holds only the mobile fallback.
    long requestId, appliedRequestId = -1;
    private final Values initial;
    final int recommendedQuality;
    Values lastRequested;
    int lastSaveFields;
    private final Map<Long, Integer> outstanding = new HashMap<>();
    private SharedPreferences defaults;

    RemoteVideoSettings(SharedPreferences defaults, int displayLongEdge) {
        this(displayLongEdge,
                defaults.getInt(DEFAULT_QUALITY, UNSET_QUALITY), defaults.getInt(DEFAULT_FRAME_RATE, 30));
        this.defaults = defaults;
    }
    RemoteVideoSettings() { this(1920, UNSET_QUALITY, 30); }
    private RemoteVideoSettings(int displayLongEdge, int quality, int frameRate) {
        // Start within common mobile decoder limits. Hardware availability and
        // maximum resolution vary, and AV1 may still need software fallback.
        // Small screens need no more than 720p; larger screens start at 1080p.
        recommendedQuality = displayLongEdge > 0 && displayLongEdge <= 1280 ? 0 : 1;
        applied = new Values(recommendedQuality, 30);
        initial = new Values(quality >= 0 && quality <= 2 ? quality : recommendedQuality,
                validFrameRate(frameRate) ? frameRate : 30);
        selection = initial;
    }
    void setSupported(boolean value){setSupported(value,false);}
    void setSupported(boolean value, boolean high) {
        boolean lostHighRate = highFrameRate && !high;
        supported = value;
        highFrameRate = value && high;
        if (!value || lostHighRate) {
            outstanding.clear();
            pending = failed = false;
        }
        if (!pending) selection = confirmedOrDefault();
    }
    private Values confirmedOrDefault() {
        Values value = appliedRequestId < 0 ? initial : applied;
        return supported && !highFrameRate && value.frameRate > 60
                ? new Values(value.quality, 60) : value;
    }
    long begin(Values value) { return begin(value, 0); }
    long begin(Values value, int saveFields) {
        if (!supported || !value.valid() || (!highFrameRate && value.frameRate > 60)) return -1;
        // Every request sends the whole selection, including edits still awaiting a reply.
        lastSaveFields = (pending ? lastSaveFields : 0) | saveFields;
        requestId = (requestId + 1) & 0xffffffffL;
        outstanding.put(requestId, lastSaveFields);
        lastRequested = selection = value;
        pending = true;
        failed = false;
        return requestId;
    }
    void receive(Values value, long responseId, boolean accepted) {
        if (!supported || !value.valid() || (!highFrameRate && value.frameRate > 60)) return;
        Integer saveFields = outstanding.remove(responseId);
        if (saveFields == null) return;
        if (accepted) {
            applied = value;
            appliedRequestId = responseId;
            outstanding.keySet().removeIf(id -> (int)(responseId - id) >= 0);
            if (defaults != null && saveFields != 0) {
                SharedPreferences.Editor edit = defaults.edit();
                if ((saveFields & SAVE_QUALITY) != 0) edit.putInt(DEFAULT_QUALITY, value.quality);
                if ((saveFields & SAVE_FRAME_RATE) != 0)
                    edit.putInt(DEFAULT_FRAME_RATE, value.frameRate);
                edit.apply();
            }
        }
        if (responseId == requestId) {
            pending = false;
            failed = !accepted;
        }
        if (!pending) selection = confirmedOrDefault();
    }
    void receive(JSONObject message){
        try{
            if(message.getInt("type")!=12)return;
            JSONObject settings=message.getJSONObject("video_settings");
            for(String key:new String[]{"quality","frame_rate","preference","request_id"}){
                Object value=settings.get(key);if(!(value instanceof Integer)&&!(value instanceof Long))return;
            }
            long quality=settings.getLong("quality"),rate=settings.getLong("frame_rate"),preference=settings.getLong("preference");
            if(quality<0||quality>2||!validFrameRate(rate)||preference<0||preference>2)return;
            Object accepted=settings.opt("accepted");if(accepted!=null&&!(accepted instanceof Boolean))return;
            receive(new Values((int)quality,(int)rate),settings.getLong("request_id"),Boolean.TRUE.equals(accepted));
        }catch(org.json.JSONException ignored){ }
    }
    void expire(long expiredId) {
        if (!pending || expiredId != requestId) return;
        // Still accept a late acknowledgement of the timed-out request.
        outstanding.keySet().removeIf(id -> id != expiredId);
        selection = confirmedOrDefault();
        pending = false;
        failed = true;
    }
    String feedback(){return !supported?L10n.tr("连接建立后可调整，需被控端支持。"):failed?L10n.tr("调整失败，请重试。"):"";}
}
