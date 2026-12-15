package cn.crossdesk.mobile;

import android.animation.Animator;
import android.animation.AnimatorListenerAdapter;
import android.animation.ValueAnimator;
import android.content.res.ColorStateList;
import android.graphics.Canvas;
import android.graphics.Color;
import android.graphics.Paint;
import android.graphics.RectF;
import android.view.Gravity;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewConfiguration;
import android.view.animation.PathInterpolator;
import android.widget.LinearLayout;
import android.widget.TextView;
import java.util.function.IntConsumer;

/** A single sliding selection highlight, matching the iOS segmented settings pickers. */
@android.annotation.SuppressLint("ViewConstructor") // Programmatic control with labels and a change callback.
final class SegmentedControl extends LinearLayout {
    private final Paint paint=new Paint(Paint.ANTI_ALIAS_FLAG);
    private final RectF highlight=new RectF(), destination=new RectF();
    private final float radius;
    private final IntConsumer changed;
    private int selected;
    private ValueAnimator animator;
    private int slideThreshold, selectionBeforeSlide;
    private float downX, downY;
    private boolean sliding;

    SegmentedControl(MobileUi ui,String[] titles,int selection,boolean enabled,IntConsumer changed){
        super(ui.context);this.changed=changed;selected=Math.max(-1,Math.min(titles.length-1,selection));
        int inset=ui.dp(MobileUi.SEGMENT_INSET),height=ui.dp(MobileUi.SEGMENT_HEIGHT)-inset*2;
        radius=height/2f;
        setGravity(Gravity.CENTER_VERTICAL);setPadding(inset,inset,inset,inset);setBackground(ui.background(ui.control,MobileUi.SEGMENT_HEIGHT/2));paint.setColor(ui.selection);
        ColorStateList colors=new ColorStateList(new int[][]{{android.R.attr.state_selected},{}},
                new int[]{ui.dark?Color.WHITE:ui.ink,ui.dark?ui.secondary:ui.ink});
        for(int i=0;i<titles.length;i++){
            final int index=i;TextView choice=ui.action(titles[i],ui.ink,()->select(index));
            choice.setTextColor(colors);
            choice.setTextSize(13);choice.setSingleLine();choice.setAutoSizeTextTypeUniformWithConfiguration(9,13,1,android.util.TypedValue.COMPLEX_UNIT_SP);choice.setMinHeight(height);choice.setSelected(i==selected);choice.setEnabled(enabled);choice.setAlpha(enabled?1:.45f);
            addView(choice,new LayoutParams(0,height,1));
        }
    }

    private RectF selectedBounds(){if(selected<0)return new RectF();View choice=getChildAt(selected);return new RectF(choice.getLeft(),choice.getTop(),choice.getRight(),choice.getBottom());}
    void enableSliding() {
        slideThreshold = ViewConfiguration.get(getContext()).getScaledTouchSlop();
    }

    @Override public boolean onInterceptTouchEvent(MotionEvent event) {
        if (slideThreshold > 0) {
            switch (event.getActionMasked()) {
                case MotionEvent.ACTION_DOWN:
                    downX = event.getX();
                    downY = event.getY();
                    sliding = false;
                    break;
                case MotionEvent.ACTION_MOVE:
                    float dx = Math.abs(event.getX() - downX);
                    if (dx > slideThreshold && dx > Math.abs(event.getY() - downY)) {
                        sliding = true;
                        selectionBeforeSlide = selected;
                        getParent().requestDisallowInterceptTouchEvent(true);
                        return true;
                    }
                    break;
            }
        }
        return super.onInterceptTouchEvent(event);
    }

    // Each segment handles its own clicks and accessibility actions. The parent only handles slides.
    @android.annotation.SuppressLint("ClickableViewAccessibility")
    @Override public boolean onTouchEvent(MotionEvent event) {
        if (!sliding) return super.onTouchEvent(event);
        int action = event.getActionMasked();
        if (action == MotionEvent.ACTION_CANCEL) {
            setSelection(selectionBeforeSlide);
            sliding = false;
        } else if (action == MotionEvent.ACTION_MOVE || action == MotionEvent.ACTION_UP) {
            float x = Math.max(getPaddingLeft(), Math.min(getWidth() - getPaddingRight() - 1, event.getX()));
            for (int i = 0; i < getChildCount(); ++i) {
                View item = getChildAt(i);
                if (item.isEnabled() && x >= item.getLeft() && x < item.getRight()) {
                    setSelection(i);
                    break;
                }
            }
            if (action == MotionEvent.ACTION_UP) {
                sliding = false;
                if (selected != selectionBeforeSlide) changed.accept(selected);
            }
        }
        return true;
    }

    private void select(int index){
        if(index==selected)return;
        setSelection(index);changed.accept(index);
    }
    void setSelection(int index){
        if(index==selected)return;
        selected=index;for(int i=0;i<getChildCount();i++)getChildAt(i).setSelected(i==selected);
        cancelAnimation();destination.set(selectedBounds());
        if(destination.isEmpty()||!isAttachedToWindow()||!isLaidOut()||highlight.isEmpty()||!ValueAnimator.areAnimatorsEnabled()){
            highlight.set(destination);invalidate();
        }else{
            // Restart from the displayed position, including when the user reverses mid-animation.
            RectF start=new RectF(highlight),end=new RectF(destination);ValueAnimator next=ValueAnimator.ofFloat(0,1);animator=next;
            next.setDuration(200);next.setInterpolator(new PathInterpolator(.25f,.1f,.25f,1));
            next.addUpdateListener(value->{
                if(animator!=value)return;float fraction=(float)value.getAnimatedValue();
                highlight.set(start.left+(end.left-start.left)*fraction,start.top+(end.top-start.top)*fraction,start.right+(end.right-start.right)*fraction,start.bottom+(end.bottom-start.bottom)*fraction);invalidate();
            });
            next.addListener(new AnimatorListenerAdapter(){@Override public void onAnimationEnd(Animator value){if(animator==value){animator=null;highlight.set(destination);invalidate();}}});next.start();
        }
    }
    void setOptionsEnabled(boolean enabled){
        for(int i=0;i<getChildCount();i++){getChildAt(i).setEnabled(enabled);getChildAt(i).setAlpha(enabled?1:.45f);}
        if(!enabled){cancelAnimation();highlight.set(destination);invalidate();}
    }
    private void cancelAnimation(){ValueAnimator old=animator;animator=null;if(old!=null)old.cancel();}
    @Override protected void onLayout(boolean changed,int left,int top,int right,int bottom){
        super.onLayout(changed,left,top,right,bottom);RectF bounds=selectedBounds();
        // Text below the picker can reflow without interrupting an unchanged highlight path.
        if(!destination.equals(bounds)){cancelAnimation();destination.set(bounds);highlight.set(bounds);}
    }
    @Override protected void dispatchDraw(Canvas canvas){canvas.drawRoundRect(highlight,radius,radius,paint);super.dispatchDraw(canvas);}
    @Override protected void onDetachedFromWindow(){cancelAnimation();highlight.set(destination);super.onDetachedFromWindow();}
}
