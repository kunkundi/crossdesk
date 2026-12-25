package cn.crossdesk.mobile;

import org.json.JSONObject;
import java.util.ArrayDeque;
import java.util.Locale;

/** Monotonic, thread-safe measurements; the UI samples these once a second, as on iOS. */
final class RemoteNetworkStatistics {
    static final class Traffic {
        final long inbound,outbound;final double loss;
        Traffic(JSONObject json){inbound=json.optLong("inbound",-1);outbound=json.optLong("outbound",-1);loss=json.optDouble("loss",Double.NaN);}
    }
    static final class Report {
        final Traffic[] traffic=new Traffic[4];final int mode;final boolean srtp;final double rtt;
        final String decoder,localEndpoint,remoteEndpoint,relayProtocol;
        Report(JSONObject json){
            String[] keys={"video","audio","data","total"};
            for(int i=0;i<keys.length;i++){JSONObject item=json.optJSONObject(keys[i]);traffic[i]=item==null?null:new Traffic(item);}
            mode=json.optInt("mode",2);srtp=json.optBoolean("srtp");rtt=json.optDouble("rtt",Double.NaN);
            decoder=json.optString("decoder","");
            relayProtocol=json.optString("relayProtocol","");
            localEndpoint=json.optString("localEndpoint","");
            remoteEndpoint=json.optString("remoteEndpoint","");
        }
    }
    static final class Snapshot {
        final Report report;final int fps,width,height;final double latency,rtt;
        final String remoteEncoder,localDecoder,host,captureMethod;
        Snapshot(Report report,int fps,int width,int height,double latency,double rtt,
                 String remoteEncoder,String localDecoder,String host,String captureMethod) {
            this.report=report;this.fps=fps;this.width=width;this.height=height;
            this.latency=latency;this.rtt=rtt;this.remoteEncoder=remoteEncoder;
            this.localDecoder=localDecoder;this.host=host;this.captureMethod=captureMethod;
        }
        String mode(){return report==null?"—":report.mode==0?L10n.tr("P2P 直连"):report.mode==1?L10n.tr("TURN 中继")+(report.relayProtocol.isEmpty()?"":" ("+report.relayProtocol+")"):"—";}
        String resolution(){return width>0&&height>0?width+" × "+height:"—";}
    }
    private static final class Frame {
        final double time,latency;Frame(double time,double latency){this.time=time;this.latency=latency;}
    }
    private Report report;
    private String remoteEncoder="", host="—", captureMethod="";
    private double reportTime,rttTime,averageRtt=Double.NaN;
    private long lastFrameId;
    private int width,height;
    private final ArrayDeque<Frame> frames=new ArrayDeque<>();
    static double now(){return System.nanoTime()/1_000_000_000.0;}
    synchronized void receiveHost(String platform, String version) {
        String name = platform.isEmpty() || platform.equals("unknown") ? "—" : RemoteShortcuts.platformName(platform);
        host = name.equals("—") && version.isEmpty() ? "—" : name + " / " + (version.isEmpty() ? "—" : version);
    }
    synchronized void receiveVideoStatus(String encoder, String method) {
        remoteEncoder = encoder;
        captureMethod = method;
    }
    synchronized void receive(Report value,double now){
        report=value;reportTime=now;
        if(!Double.isFinite(value.rtt)||value.rtt<0||value.rtt>2000)return;
        averageRtt=Double.isFinite(averageRtt)&&now-rttTime<3?averageRtt+.25*(value.rtt-averageRtt):value.rtt;rttTime=now;
    }
    synchronized long lastFrameId() { return lastFrameId; }
    synchronized void frame(long id,double latency,int width,int height,double now){
        if(id<=lastFrameId||width<=0||height<=0)return;lastFrameId=id;this.width=width;this.height=height;
        // Native code validates clock calibration before adding local decode/render waits.
        // A valid but slow frame must not disappear just because its delay exceeds 5 s.
        prune(now);frames.addLast(new Frame(now,Double.isFinite(latency)&&latency>=0?latency:Double.NaN));
        while(frames.size()>240)frames.removeFirst();
    }
    synchronized void resetVideo(){frames.clear();width=height=0;}
    synchronized Snapshot snapshot(double now){
        prune(now);double total=0;int count=0;
        for(Frame frame:frames)if(Double.isFinite(frame.latency)){total+=frame.latency;count++;}
        return new Snapshot(now-reportTime<3?report:null,frames.size(),width,height,count==0?Double.NaN:total/count,now-rttTime<3?averageRtt:Double.NaN,remoteEncoder,report==null?"":report.decoder,host,captureMethod);
    }
    private void prune(double now){while(!frames.isEmpty()&&now-frames.peekFirst().time>=1)frames.removeFirst();}
    static String bitrate(long value){return value<0?"—":value>=1_000_000?String.format(Locale.ROOT,"%.1f Mbps",value/1_000_000.0):value>=1000?String.format(Locale.ROOT,"%.0f Kbps",value/1000.0):value+" bps";}
    static String loss(double value){return Double.isFinite(value)&&value>=0?String.format(Locale.ROOT,"%.1f%%",value*100):"—";}
    static String latency(double value){return !Double.isFinite(value)||value<0?"—":value<1?"<1 ms":String.format(Locale.ROOT,"%.0f ms",value);}
}
