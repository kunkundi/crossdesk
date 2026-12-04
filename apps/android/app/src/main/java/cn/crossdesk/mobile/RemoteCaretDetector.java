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
    /**
     * 两帧差异集中在一条细而高的竖线上，且贴近点击中心时，判为文本光标闪烁。
     * 判定要比“窄而高”严格得多：远端鼠标指针（箭头或 I 形光标）、窗口边框、
     * 滚动条、图标高亮等变化都可能在局部呈竖线状，但它们要么更宽、要么更矮，
     * 要么不是一列贯穿的细线，因此都会在这里被排除。
     */
    private static boolean isCaret(Frame first,Frame second){
        if(first.width!=second.width||first.height!=second.height)return false;
        int width=first.width,height=first.height;
        int threshold=40;
        int minX=width,maxX=-1,minY=height,maxY=-1,count=0,wideRows=0;
        int[] columns=new int[width];
        for(int y=0;y<height;y++){
            int row=y*width;
            int rowChanges=0;
            for(int x=0;x<width;x++){
                if(Math.abs(first.gray[row+x]-second.gray[row+x])>=threshold){
                    count++;
                    rowChanges++;
                    columns[x]++;
                    if(x<minX)minX=x;if(x>maxX)maxX=x;
                    if(y<minY)minY=y;if(y>maxY)maxY=y;
                }
            }
            if(rowChanges>3)wideRows++;
        }
        if(count==0)return false;
        int boxWidth=maxX-minX+1,boxHeight=maxY-minY+1;
        // 光标只有 1～2 个远端像素宽（高 DPI 下 3～4 个）；鼠标指针至少 8～12 个像素宽。
        int maxWidth=Math.max(3,width/16);
        int minHeight=Math.max(8,height/5);
        if(boxWidth>maxWidth||boxHeight<minHeight)return false;
        // 光标高度约等于字号，不应占满整块采样区域（整列的窗口边框会被排除）。
        if(boxHeight>height*.85f)return false;
        int maxColumn=0,strongColumns=0;
        for(int column:columns){
            if(column>maxColumn)maxColumn=column;
            if(column>=Math.max(3,boxHeight/3))strongColumns++;
        }
        // 变化必须有一列几乎贯穿整个高度，且明显变化的列不超过 3 列。
        if(maxColumn<boxHeight*.6f||strongColumns>3)return false;
        // 每一行最多只有 3 个变化像素：I 形光标上下两端的横杠、图标、边框
        // 都会出现明显更宽的行，据此排除。
        if(wideRows>2)return false;
        // 变化像素量应接近“一条线”，而不是一片区域。
        if(count<Math.max(6,boxHeight*.5f)||count>boxHeight*3.5f)return false;
        float center=(minX+maxX)/2f;
        return Math.abs(center-(width-1)/2f)<=width*.35f;
    }
}
