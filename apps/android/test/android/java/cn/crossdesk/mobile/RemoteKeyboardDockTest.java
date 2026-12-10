package cn.crossdesk.mobile;

import android.content.Context;
import android.content.SharedPreferences;
import android.view.View;
import android.view.ViewGroup;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.TextView;
import androidx.test.ext.junit.runners.AndroidJUnit4;
import androidx.test.platform.app.InstrumentationRegistry;
import java.lang.reflect.Field;
import java.lang.reflect.Proxy;
import java.util.concurrent.FutureTask;
import org.junit.Test;
import org.junit.runner.RunWith;
import static org.junit.Assert.*;

/** Android's real measure/layout and reparenting, without a live remote session or IME. */
@RunWith(AndroidJUnit4.class)
public class RemoteKeyboardDockTest {
    private static Field field(Class<?> type,String name) throws Exception {
        Field field=type.getDeclaredField(name);field.setAccessible(true);return field;
    }
    @Test public void allEdgesNativeAndComputerPreserveEditorAndCloseCleanly() throws Exception {
        FutureTask<Void> task=new FutureTask<>(()->{
            Context context=InstrumentationRegistry.getInstrumentation().getTargetContext();
            SharedPreferences prefs=context.getSharedPreferences("input-options-dock-test",Context.MODE_PRIVATE);
            SessionControls.Actions actions=(SessionControls.Actions)Proxy.newProxyInstance(
                    SessionControls.Actions.class.getClassLoader(),new Class<?>[]{SessionControls.Actions.class},
                    (proxy,method,args)->method.getReturnType()==boolean.class?false:null);
            int[] inset={0};
            SessionControls controls=new SessionControls(context,new MobileUi(context),value->inset[0]=value,actions);
            field(SessionControls.class,"inputDefaults").set(controls,prefs);
            RemoteKeyboard keyboard=(RemoteKeyboard)field(SessionControls.class,"keyboard").get(controls);
            FrameLayout bar=(FrameLayout)field(SessionControls.class,"keyboardBar").get(controls);
            LinearLayout toolbar=(LinearLayout)field(SessionControls.class,"keyboardToolbar").get(controls);
            ViewGroup editorParent=(ViewGroup)keyboard.editor.getParent();
            float density=context.getResources().getDisplayMetrics().density;
            int width=Math.round(400*density),height=Math.round(800*density);
            Field application=field(L10n.class,"application");Object oldApplication=application.get(null);
            try {
                keyboard.open();
                for(String language:new String[]{"en","zh-Hans"}) {
                    android.content.res.Configuration config=new android.content.res.Configuration(context.getResources().getConfiguration());
                    config.setLocale(java.util.Locale.forLanguageTag(language));
                    application.set(null,context.createConfigurationContext(config));
                for(boolean computer:new boolean[]{false,true}) {
                    field(RemoteKeyboard.class,"computer").setBoolean(keyboard,computer);
                    var render=RemoteKeyboard.class.getDeclaredMethod("render");render.setAccessible(true);render.invoke(keyboard);
                    for(int position:new int[]{0,1,2,3,0}) {
                        assertTrue(prefs.edit().putInt("keyboardBarPosition",position).commit());
                        controls.requestLayout();
                        controls.measure(View.MeasureSpec.makeMeasureSpec(width,View.MeasureSpec.EXACTLY),
                                View.MeasureSpec.makeMeasureSpec(height,View.MeasureSpec.EXACTLY));
                        controls.layout(0,0,width,height);
                        assertSame(editorParent,keyboard.editor.getParent());
                        assertEquals(View.VISIBLE,bar.getVisibility());
                        assertEquals(position>=2?LinearLayout.VERTICAL:LinearLayout.HORIZONTAL,toolbar.getOrientation());
                        if(position==0) {
                            assertEquals(keyboard.getTop(),bar.getBottom());
                            assertEquals(height-bar.getTop(),inset[0]);
                        } else {
                            assertEquals(height-keyboard.getTop(),inset[0]);
                            assertEquals(0,bar.getTop());
                        }
                        if(position==2) assertEquals(0,bar.getLeft());
                        if(position==3) assertEquals(width,bar.getRight());
                        if(position<2) assertEquals(width,bar.getWidth());
                        else {
                            assertEquals(Math.round(36*density),bar.getWidth());
                            assertEquals(Math.round(2*density),toolbar.getPaddingLeft());
                            assertEquals(keyboard.getTop(),bar.getBottom());
                            TextView switchKey=(TextView)field(RemoteKeyboard.class,"switchButton").get(keyboard);
                            assertEquals(Math.round(2*density),switchKey.getPaddingLeft());
                            assertEquals(2,switchKey.getMaxLines());
                            assertNotNull(switchKey.getLayout());
                            assertEquals(0,switchKey.getLayout().getEllipsisCount(switchKey.getLineCount()-1));

                        }
                        assertTrue(bar.getWidth()>0&&bar.getHeight()>0);
                    }
                }
                }
                keyboard.close();
                assertEquals(View.GONE,bar.getVisibility());
                assertEquals(View.GONE,keyboard.getVisibility());
            } finally {keyboard.close();application.set(null,oldApplication);prefs.edit().clear().commit();}
            return null;
        });
        InstrumentationRegistry.getInstrumentation().runOnMainSync(task);task.get();
    }
}
