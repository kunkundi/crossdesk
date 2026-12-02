package cn.crossdesk.mobile;

import android.graphics.Bitmap;
import android.os.Handler;
import android.os.Looper;
import java.util.ArrayList;
import java.util.List;
import java.util.function.Consumer;

/**
 * 点击后采样点击位置附近的小块远端画面，利用文本光标约 0.5 秒周期的闪烁
 * 判断是否点进了输入框。相比识别整个对话框，只需要很小的截图和简单的像素比较。
 */
final class RemoteCaretDetector {
    interface Source { void capture(float x,float y,Consumer<Frame> done); }
    interface Listener { void onCaretDetected(); }

    static final class Frame {
        final long at;
        final int width,height;
        final int[] gray;
        Frame(long at,int width,int height,int[] gray){this.at=at;this.width=width;this.height=height;this.gray=gray;}
        static Frame from(Bitmap bitmap,long at){
            int width=bitmap.getWidth(),height=bitmap.getHeight();
            int[] pixels=new int[width*height];
            bitmap.getPixels(pixels,0,width,0,0,width,height);
            int[] gray=new int[pixels.length];
            for(int i=0;i<pixels.length;i++){
                int color=pixels[i];
                gray[i]=(((color>>16)&255)*30+((color>>8)&255)*59+(color&255)*11)/100;
            }
            return new Frame(at,width,height,gray);
        }
    }

    // Windows 默认光标闪烁约 530 ms 亮、530 ms 灭。点击后密集采样，
    // 只要跨过一次闪烁变化就立即弹键盘；最早的样本也覆盖“刚获得焦点时画出的光标”。
    private static final long[] DELAYS={80,180,300,430,570,720,880,1050,1250};
    private final Source source;
    private final Listener listener;
    private final Handler handler=new Handler(Looper.getMainLooper());
    private final List<Frame> frames=new ArrayList<>();
    private int generation;
    private boolean detected;

    RemoteCaretDetector(Source source,Listener listener){this.source=source;this.listener=listener;}

    void start(float x,float y){
        cancel();
        final int token=++generation;
        detected=false;
        frames.clear();
        for(long delay:DELAYS)handler.postDelayed(()->capture(token,x,y),delay);
    }
    void cancel(){
        generation++;
        detected=false;
        frames.clear();
        handler.removeCallbacksAndMessages(null);
    }
    private void capture(int token,float x,float y){
        if(token!=generation||detected)return;
        source.capture(x,y,frame->{
            if(token!=generation||detected||frame==null)return;
            for(Frame previous:frames){
                long delta=frame.at-previous.at;
                if(delta>=80&&delta<=1400&&isCaret(previous,frame)){
                    detected=true;
                    frames.clear();
                    listener.onCaretDetected();
                    return;
                }
            }
            frames.add(frame);
            if(frames.size()>6)frames.remove(0);
        });
    }
    /** 两帧差异集中在一条窄而高的竖线上，且靠近点击中心时，判为文本光标闪烁。 */
    private static boolean isCaret(Frame first,Frame second){
        if(first.width!=second.width||first.height!=second.height)return false;
        int width=first.width,height=first.height;
        int threshold=40;
        int minX=width,maxX=-1,minY=height,maxY=-1,count=0;
        int[] columns=new int[width];
        for(int y=0;y<height;y++){
            int row=y*width;
            for(int x=0;x<width;x++){
                if(Math.abs(first.gray[row+x]-second.gray[row+x])>=threshold){
                    count++;
                    columns[x]++;
                    if(x<minX)minX=x;if(x>maxX)maxX=x;
                    if(y<minY)minY=y;if(y>maxY)maxY=y;
                }
            }
        }
        if(count==0)return false;
        int boxWidth=maxX-minX+1,boxHeight=maxY-minY+1;
        int maxWidth=Math.max(6,width/8);
        int minHeight=Math.max(6,height/6);
        if(boxWidth>maxWidth||boxHeight<minHeight)return false;
        int maxColumn=0,strongColumns=0;
        for(int column:columns){
            if(column>maxColumn)maxColumn=column;
            if(column>=Math.max(3,boxHeight/3))strongColumns++;
        }
        if(maxColumn<boxHeight*.35f||strongColumns>6)return false;
        if(count<Math.max(6,boxHeight*.5f)||count>width*height/4)return false;
        float center=(minX+maxX)/2f;
        return Math.abs(center-(width-1)/2f)<=width*.5f;
    }
}
