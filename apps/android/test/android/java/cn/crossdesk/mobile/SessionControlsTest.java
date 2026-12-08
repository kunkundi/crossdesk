package cn.crossdesk.mobile;

import android.content.Context;
import android.view.View;
import androidx.test.ext.junit.runners.AndroidJUnit4;
import androidx.test.platform.app.InstrumentationRegistry;
import org.junit.Test;
import org.junit.runner.RunWith;
import static org.junit.Assert.*;

/** 只验证常驻栏本机的显示、收起与占位回调，远端动作另做联调。 */
@RunWith(AndroidJUnit4.class)
public class SessionControlsTest {
    private static final class Actions implements SessionControls.Actions {
        int lastKey,chords,railInset=-1;
        public void disconnect(){}
        public void display(){}
        public void clipboard(){}
        public void key(int code){lastKey=code;}
        public void chord(int code,int[] modifiers){chords++;lastKey=code;}
        public void shortcut(int code){lastKey=code;}
        public void text(String value){}
        public void mute(){}
        public void mouse(){}
        public void virtualMouse(){}
        public boolean autoRotate(){return false;}
        public void setAutoRotate(boolean enabled){}
        public void videoSettings(int field,int value){}
        public void retryVideoSettings(){}
        public void sendFile(){}
        public void saveFile(){}
        public void secureAttention(){}
        public void railInset(int width){railInset=width;}
    }

    private static Object field(Object target,String name){
        try{var f=target.getClass().getDeclaredField(name);f.setAccessible(true);return f.get(target);}
        catch(ReflectiveOperationException error){throw new AssertionError(error);}
    }
    private static View bar(SessionControls controls){return (View)field(controls,"bar");}
    private static View orb(SessionControls controls){return (View)field(controls,"orb");}
    private static View barButton(SessionControls controls,String key){
        View bar=bar(controls);
        for(int i=0;i<((android.view.ViewGroup)bar).getChildCount();i++){
            View child=((android.view.ViewGroup)bar).getChildAt(i);
            CharSequence description=child.getContentDescription();
            if(description!=null&&description.toString().startsWith(key))return child;
        }
        throw new AssertionError(key);
    }
    private static void layout(View controls,int widthDp,int heightDp){
        MobileUi ui=new MobileUi(controls.getContext());
        int width=ui.dp(widthDp),height=ui.dp(heightDp);
        controls.measure(View.MeasureSpec.makeMeasureSpec(width,View.MeasureSpec.EXACTLY),
                View.MeasureSpec.makeMeasureSpec(height,View.MeasureSpec.EXACTLY));
        controls.layout(0,0,width,height);
    }
    private static SessionControls controls(Actions actions){
        Context context=InstrumentationRegistry.getInstrumentation().getTargetContext();
        SessionControls controls=new SessionControls(context,new MobileUi(context),ignored->{},actions);
        controls.videoSize(1920,1080);
        return controls;
    }
    private static void onMain(Runnable test){InstrumentationRegistry.getInstrumentation().runOnMainSync(test);}

    @Test public void barIsTheDefaultEntryAndCollapsesIntoTheOrb(){
        onMain(()->{
            Actions actions=new Actions();
            SessionControls controls=controls(actions);
            MobileUi ui=new MobileUi(controls.getContext());
            layout(controls,800,400);
            // 栏是默认入口，球只在整组收起后出现。
            assertEquals(View.VISIBLE,bar(controls).getVisibility());
            assertEquals(View.GONE,orb(controls).getVisibility());
            // 横屏竖栏独立占位：min(62dp, 屏宽/4)。
            assertEquals(Math.min(ui.dp(62),controls.getWidth()/4),actions.railInset);

            ((View)field(controls,"barCollapse")).performClick();
            layout(controls,800,400);
            assertEquals(View.GONE,bar(controls).getVisibility());
            assertEquals(View.VISIBLE,orb(controls).getVisibility());
            // 收起后画面回到全宽。
            assertEquals(0,actions.railInset);

            // 点球只恢复栏，不默认弹出面板。
            orb(controls).performClick();
            layout(controls,800,400);
            assertEquals(View.VISIBLE,bar(controls).getVisibility());
            assertEquals(View.GONE,orb(controls).getVisibility());
            assertNull(field(controls,"menu"));
        });
    }

    @Test public void portraitBarSitsAtTheBottomWithoutReservingWidth(){
        onMain(()->{
            Actions actions=new Actions();
            SessionControls controls=controls(actions);
            MobileUi ui=new MobileUi(controls.getContext());
            layout(controls,400,800);
            assertEquals(0,actions.railInset);
            assertEquals(0,bar(controls).getLeft());
            assertEquals(controls.getWidth(),bar(controls).getRight());
            assertEquals(controls.getHeight()-ui.dp(54),bar(controls).getTop());
            // 竖屏即使收起，画面本来就是全宽，占位保持 0。
            ((View)field(controls,"barCollapse")).performClick();
            layout(controls,400,800);
            assertEquals(0,actions.railInset);
        });
    }

    @Test public void barShortcutsReuseTheChordPathAndSkipUnsupportedHosts(){
        onMain(()->{
            Actions actions=new Actions();
            SessionControls controls=controls(actions);
            controls.setHostPlatform("windows");
            layout(controls,800,400);
            barButton(controls,"显示桌面").performClick();
            assertEquals(0x44,actions.lastKey);
            barButton(controls,"展示所有窗口").performClick();
            assertEquals(0x09,actions.lastKey);
            // 非 Windows 被控端按钮仍可点，但不发送按键。
            controls.setHostPlatform("linux");
            int chords=actions.chords;
            barButton(controls,"显示桌面").performClick();
            assertEquals(chords,actions.chords);
        });
    }

    @Test public void operateButtonOpensAndClosesThePanelWithoutTouchingTheBar(){
        onMain(()->{
            Actions actions=new Actions();
            SessionControls controls=controls(actions);
            layout(controls,800,400);
            barButton(controls,"操作").performClick();
            assertNotNull(field(controls,"menu"));
            assertEquals(View.VISIBLE,bar(controls).getVisibility());
            // 面板自己的关闭不影响栏。
            ((View)field(controls,"shield")).performClick();
            layout(controls,800,400);
            assertNull(field(controls,"menu"));
            assertEquals(View.VISIBLE,bar(controls).getVisibility());
            assertEquals(View.GONE,orb(controls).getVisibility());
        });
    }
}
