package cn.crossdesk.mobile;

import org.json.JSONArray;
import org.json.JSONObject;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;
import java.util.HashSet;
import java.util.Set;

/** Host-confirmed desktop modes. Requests are scoped to the native display identity. */
final class RemoteDisplayResolutions {
    static final class Mode {
        final int width, height;
        Mode(int width,int height){this.width=width;this.height=height;}
        boolean same(Mode other){return other!=null&&width==other.width&&height==other.height;}
        String label(){return width+" × "+height;}
    }
    static final class Display {
        final int id;
        final String key;
        final Mode current, pixelSize;
        final JSONObject snapshot;
        final boolean virtualFollow;
        final List<Mode> modes=new ArrayList<>();
        Display(JSONObject value)throws Exception{
            id=(int)integer(value,"display_id",0,31);
            Object identity=value.get("display_key");
            if(!(identity instanceof String))throw new IllegalArgumentException();
            key=(String)identity;
            if(key.isEmpty()||key.getBytes(StandardCharsets.UTF_8).length>1024||key.indexOf('\0')>=0)throw new IllegalArgumentException();
            snapshot=value;
            virtualFollow=value.optBoolean("virtual_follow");
            current=mode(value);
            pixelSize=pixelSize(value);
            JSONArray options=value.getJSONArray("modes");
            if(options.length()>256)throw new IllegalArgumentException();
            for(int i=0;i<options.length();i++){
                Mode item=mode(options.getJSONObject(i));
                if(!supports(item))modes.add(item);
            }
        }
        boolean supports(Mode value){for(Mode item:modes)if(item.same(value))return true;return false;}
    }
    static final class Request {
        final int displayId;
        final String displayKey;
        final Mode mode;
        final long id;
        final boolean automatic,virtualFollow,fixedOnVirtualDisplay;
        final int viewportScale;
        Request(Display display,Mode mode,long id,boolean automatic,boolean virtualFollow,int viewportScale){
            this.displayId=display.id;this.displayKey=display.key;this.mode=mode;this.id=id;
            this.automatic=automatic;this.virtualFollow=virtualFollow;this.viewportScale=viewportScale;
            fixedOnVirtualDisplay=!automatic&&display.virtualFollow&&display.snapshot.optBoolean("supports_virtual_follow");
        }
        boolean confirms(Display display){
            return display!=null&&display.id==displayId&&display.key.equals(displayKey)&&display.current.same(mode)
                    &&(display.virtualFollow==virtualFollow||(fixedOnVirtualDisplay&&display.virtualFollow
                    &&display.snapshot.optBoolean("supports_virtual_follow")&&display.supports(mode)));
        }
        boolean matches(JSONObject value)throws Exception{
            return integer(value,"request_id",1,0xffffffffL)==id&&integer(value,"display_id",0,31)==displayId
                    &&displayKey.equals(value.get("display_key"))&&mode.same(mode(value))
                    &&virtualFollow==value.optBoolean("virtual_follow")&&viewportScale==value.optInt("viewport_scale",0);
        }
    }
    private List<Display> displays=new ArrayList<>();
    final Set<String> following=new HashSet<>();
    private String lastKey="";
    private Mode lastSize;
    private boolean fallback, canRetryResize;
    private long lastId;
    Request requested;
    boolean pending,failed;
    boolean desktopAvailable=true;
    Display display(int id){for(Display display:displays)if(display.id==id)return display;return null;}
    Request begin(int displayId,Mode mode){
        Display display=display(displayId);
        if(pending||display==null||!display.supports(mode)||(!display.virtualFollow&&display.current.same(mode)))return null;
        return start(display,mode,false,false,0);
    }
    private Request start(Display display,Mode mode,boolean automatic,boolean virtualFollow,int scale) {
        lastId=lastId==0xffffffffL?1:lastId+1;
        requested=new Request(display,mode,lastId,automatic,virtualFollow,scale);
        if (!automatic) canRetryResize = false;
        pending=true;failed=false;fallback=false;return requested;
    }
    // Only retry replacement of a live virtual display. A failed first
    // activation may be a declined driver prompt.
    boolean retryingResize() {
        if (!canRetryResize || pending) return false;
        if (fallback) return true;
        for (Display display : displays)
            if (display.key.equals(lastKey)) return !failed && !display.virtualFollow;
        return false;
    }
    void invalidateViewport() { lastKey=""; canRetryResize=false; }
    void select(Display display,boolean follow) {
        if(follow)following.add(display.key);else following.remove(display.key);
        invalidateViewport();fallback=false;failed=false;
        // Retire a timed-out request without recycling its ID.
        requested=null;
    }
    Request match(Display display,int width,int height,boolean mac,boolean privacy) {
        Mode size=new Mode(width&~1,height&~1);
        if(pending||!following.contains(display.key)||size.width<320||size.height<320||display.modes.isEmpty())return null;
        boolean same=display.key.equals(lastKey)&&size.same(lastSize);
        boolean retry = same && retryingResize();
        if (same && !retry && !fallback) return null;
        boolean fixedOnly = same && fallback && !retry;
        canRetryResize = !same && display.virtualFollow;
        lastKey=display.key;lastSize=size;fallback=false;
        if(fixedOnly&&display.virtualFollow)return null;
        try {
            JSONObject query=new JSONObject().put("display",display.snapshot).put("width",size.width)
                    .put("height",size.height).put("mac",mac).put("privacy",privacy).put("fallback",fixedOnly);
            JSONObject result=new JSONObject(NativeSession.matchDisplayResolution(query.toString()));
            Mode target=mode(result);
            boolean virtual=result.getBoolean("virtual_follow");
            int scale=result.getInt("viewport_scale");
            if(target.same(display.current)&&virtual==display.virtualFollow){failed=false;return null;}
            return start(display,target,true,virtual,scale);
        }catch(Exception invalid){failed=true;return null;}
    }
    void expire(long id){
        if(pending&&requested!=null&&requested.id==id){pending=false;failed=true;fallback=requested.virtualFollow;}
    }
    Display receive(JSONObject message){
        try{
            int type=message.getInt("type");JSONArray values;JSONObject response=null;
            if(type==3){
                JSONObject host=message.getJSONObject("host_info");
                if(host.optBoolean("other_controllers_connected"))invalidateViewport();
                values=host.has("display_resolutions")?host.getJSONArray("display_resolutions"):new JSONArray();
            }
            else if(type==16){response=message.getJSONObject("display_resolution");if(requested==null||!requested.matches(response)||!(response.get("accepted") instanceof Boolean))return null;values=message.getJSONArray("display_resolutions");}
            else return null;
            if(values.length()>32)return null;
            List<Display> actual=new ArrayList<>();
            for(int i=0;i<values.length();i++){
                Display display=new Display(values.getJSONObject(i));
                for(Display previous:actual)if(previous.id==display.id)return null;
                actual.add(display);
            }
            displays=actual;
            if(response!=null){
                Display display=display(requested.displayId);pending=false;
                failed=!response.getBoolean("accepted")||!requested.confirms(display);
                fallback=failed&&requested.virtualFollow;
                if(!failed&&!requested.automatic){select(display,false);return display;}
                requested=null;
            }else if(pending){
                Display display=display(requested.displayId);
                if(display!=null&&!display.key.equals(requested.displayKey)){
                    // A replacement monitor must not inherit an in-flight request.
                    pending=false;requested=null;invalidateViewport();
                }else if(!requested.automatic&&(display==null||!display.supports(requested.mode)))expire(requested.id);
            }
        }catch(Exception ignored){ /* Ignore malformed or unrelated control messages. */ }
        return null;
    }
    String feedback(){return pending?L10n.tr("等待电脑端确认…"):failed?L10n.tr("调整失败，请重试。"):"";}
    static Mode pixelSize(JSONObject value)throws Exception{
        return value.has("pixel_size") ? mode(value.getJSONObject("pixel_size")) : null;
    }
    static Mode mode(JSONObject value)throws Exception{return new Mode((int)integer(value,"width",1,32768),(int)integer(value,"height",1,32768));}
    private static long integer(JSONObject value,String key,long min,long max)throws Exception{
        Object raw=value.get(key);
        if(!(raw instanceof Integer)&&!(raw instanceof Long))throw new IllegalArgumentException();
        long number=((Number)raw).longValue();if(number<min||number>max)throw new IllegalArgumentException();return number;
    }
}
