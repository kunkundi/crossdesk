package cn.crossdesk.mobile;

import android.content.Context;
import android.content.res.ColorStateList;
import android.graphics.*;
import android.graphics.drawable.Drawable;
import android.graphics.drawable.GradientDrawable;
import android.graphics.drawable.RippleDrawable;
import android.graphics.drawable.StateListDrawable;
import android.util.TypedValue;
import android.view.*;
import android.widget.*;

/** CrossDesk 2.0 Aero Command visual tokens and flat zero-gradient UI primitives. Values in dp/sp. */
final class MobileUi {
    static final int DANGER_FILL = 0xFFE03131;
    static final int CONTROL_RADIUS = 10;
    static final int CARD_RADIUS = 14;
    static final int SHEET_RADIUS = 22;
    static final int SETTINGS_CARD_RADIUS = CARD_RADIUS;
    static final int SEGMENT_HEIGHT = 32, SEGMENT_INSET = 2;

    final Context context;
    final boolean dark;
    final int background, surface, surfaceElevated, floatingBg, floatingBorder, input, ink, secondary, mutedIcon;
    final int line, separator, borderStrong, blue, red, green;
    final int primaryFill, control, selection, accentSurface, accentSoftText;
    final int warning, warningSurface, errorSurface, successSurface;

    MobileUi(Context context) {
        this.context = context;
        TypedValue value = new TypedValue();
        dark = context.getTheme().resolveAttribute(R.attr.appDarkTheme, value, true) && value.data != 0;
        background = context.getColor(dark ? R.color.app_background_dark : R.color.app_background_light);
        surface = dark ? 0xFF292A2D : 0xFFF7F9FC;
        surfaceElevated = dark ? 0xFF2E3034 : 0xFFFFFFFF;
        floatingBg = dark ? 0xFF2B2C30 : 0xFFFFFFFF;
        floatingBorder = dark ? 0xFF3E4148 : 0xFFE1E8F0;
        input = dark ? 0xFF1B1C1E : 0xFFF4F7FB;
        ink = dark ? 0xFFF3F5F8 : 0xFF111827;
        secondary = dark ? 0xFFA3AAB4 : 0xFF5B6779;
        mutedIcon = dark ? 0xFF747B86 : 0xFF8D98A8;
        line = dark ? 0xFF35373C : 0xFFE6ECF3;
        separator = dark ? 0xFF2F3135 : 0xFFEEF2F7;
        borderStrong = dark ? 0xFF464950 : 0xFFD3DCE8;
        blue = dark ? 0xFF4D9BFF : 0xFF1A73E8;
        red = dark ? 0xFFF26464 : DANGER_FILL;
        green = dark ? 0xFF34D399 : 0xFF0F9D68;
        primaryFill = blue;
        control = dark ? 0xFF1E1F22 : 0xFFEEF2F7;
        selection = dark ? 0xFF383B42 : 0xFFFFFFFF;
        accentSurface = dark ? 0xFF223247 : 0xFFEBF3FE;
        accentSoftText = dark ? 0xFF9AC6FF : 0xFF1458B8;
        warning = dark ? 0xFFFBBF24 : 0xFFC27803;
        warningSurface = dark ? 0xFF392E16 : 0xFFFEF4DE;
        errorSurface = dark ? 0xFF3D2224 : 0xFFFEECEC;
        successSurface = dark ? 0xFF1B342B : 0xFFE7F7F0;
    }

    int dp(float value) { return Math.round(dpF(value)); }

    float dpF(float value) { return value * context.getResources().getDisplayMetrics().density; }

    GradientDrawable background(int color, int radius) {
        GradientDrawable shape = new GradientDrawable();
        shape.setColor(color);
        shape.setCornerRadius(dp(radius));
        return shape;
    }

    GradientDrawable topRounded(int color, int radius) {
        GradientDrawable shape = new GradientDrawable();
        shape.setColor(color);
        float r = dp(radius);
        shape.setCornerRadii(new float[]{r, r, r, r, 0, 0, 0, 0});
        return shape;
    }

    GradientDrawable outlined(int fill, int stroke, float strokeDp, int radius) {
        GradientDrawable shape = background(fill, radius);
        shape.setStroke(Math.max(1, dp(strokeDp)), stroke);
        return shape;
    }

    Drawable ripple(int fill, int radius) {
        int rippleColor = dark ? 0x26FFFFFF : 0x16111827;
        return new RippleDrawable(ColorStateList.valueOf(rippleColor), background(fill, radius), null);
    }

    Drawable fieldBackground() {
        StateListDrawable states = new StateListDrawable();
        GradientDrawable focused = outlined(background, blue, 1.5f, CONTROL_RADIUS);
        states.addState(new int[]{android.R.attr.state_focused}, focused);
        GradientDrawable normal = outlined(input, line, 1f, CONTROL_RADIUS);
        states.addState(new int[]{}, normal);
        return states;
    }

    /** Borderless tonal surface card sitting cleanly on #FFFFFF / #212121. */
    void card(View view, int radius) {
        view.setBackground(background(surface, radius));
        view.setClipToOutline(true);
    }

    /** Floating elevated panel/island with crisp 1dp border. */
    void floatingCard(View view, int radius) {
        view.setBackground(outlined(floatingBg, floatingBorder, 1f, radius));
        view.setClipToOutline(true);
    }

    FrameLayout shadowCard(View content, int radius) {
        card(content, radius);
        FrameLayout wrapper = new FrameLayout(context);
        wrapper.setClipChildren(false);
        wrapper.setClipToPadding(false);
        wrapper.addView(content, new FrameLayout.LayoutParams(-1, -2));
        return wrapper;
    }

    LinearLayout column() { LinearLayout v = new LinearLayout(context); v.setOrientation(LinearLayout.VERTICAL); return v; }

    LinearLayout pageColumn(int maxWidth) {
        LinearLayout v = new LinearLayout(context) {
            @Override protected void onMeasure(int widthSpec, int heightSpec) {
                if (maxWidth > 0 && MeasureSpec.getSize(widthSpec) > dp(maxWidth))
                    widthSpec = MeasureSpec.makeMeasureSpec(dp(maxWidth), MeasureSpec.EXACTLY);
                super.onMeasure(widthSpec, heightSpec);
            }
        };
        v.setOrientation(LinearLayout.VERTICAL);
        return v;
    }

    LinearLayout row() { LinearLayout v = new LinearLayout(context); v.setGravity(Gravity.CENTER_VERTICAL); return v; }

    TextView text(String title, int size, boolean bold) {
        TextView v = new TextView(context);
        v.setText(title);
        v.setTextSize(size);
        v.setTextColor(ink);
        v.setIncludeFontPadding(false);
        if (bold) v.setTypeface(null, Typeface.BOLD);
        return v;
    }

    TextView action(String title, int color, Runnable click) {
        TextView v = text(title, 15, true);
        v.setGravity(Gravity.CENTER);
        v.setTextColor(color);
        v.setMinHeight(dp(42));
        v.setClickable(true);
        v.setFocusable(true);
        v.setOnClickListener(ignored -> click.run());
        v.setAccessibilityDelegate(new View.AccessibilityDelegate() {
            @Override public void onInitializeAccessibilityNodeInfo(View host, android.view.accessibility.AccessibilityNodeInfo info) {
                super.onInitializeAccessibilityNodeInfo(host, info);
                info.setClassName("android.widget.Button");
            }
        });
        return v;
    }

    /** Flat zero-gradient Aero blue primary button (compact 42dp default). */
    TextView primary(String title, Runnable click) {
        TextView v = action(title, Color.WHITE, click);
        v.setTextSize(14.5f);
        v.setMinHeight(dp(42));
        v.setMaxLines(2);
        v.setAutoSizeTextTypeUniformWithConfiguration(11, 15, 1, TypedValue.COMPLEX_UNIT_SP);
        v.setBackground(new RippleDrawable(ColorStateList.valueOf(0x28FFFFFF), background(primaryFill, CONTROL_RADIUS), null));
        return v;
    }

    TextView softButton(String title, Runnable click) {
        TextView v = action(title, accentSoftText, click);
        v.setTextSize(13);
        v.setMinHeight(dp(36));
        v.setPadding(dp(12), 0, dp(12), 0);
        v.setBackground(ripple(accentSurface, CONTROL_RADIUS));
        return v;
    }

    View iconButton(String icon, String label, Runnable click) {
        FrameLayout box = new FrameLayout(context);
        box.setBackground(ripple(surface, CONTROL_RADIUS));
        Icon glyph = new Icon(context, icon, ink);
        FrameLayout.LayoutParams p = new FrameLayout.LayoutParams(dp(20), dp(20), Gravity.CENTER);
        box.addView(glyph, p);
        box.setContentDescription(label);
        box.setClickable(true);
        box.setFocusable(true);
        box.setOnClickListener(v -> click.run());
        return box;
    }

    /** Sleek Aero capsule switch (36x20dp pill + 15dp centered floating white dot, matches H5 design 1:1). */
    CompoundButton aeroSwitch() {
        return new AeroSwitch(context, this);
    }

    void styleSwitch(Switch sw) {
        sw.setTextColor(ink);
        sw.setShowText(false);
        int trackW = dp(36), trackH = dp(20), thumbD = dp(15), inset = dp(2.5f);
        StateListDrawable track = new StateListDrawable();
        GradientDrawable onTrack = background(primaryFill, 10);
        onTrack.setSize(trackW, trackH);
        GradientDrawable offTrack = background(borderStrong, 10);
        offTrack.setSize(trackW, trackH);
        track.addState(new int[]{android.R.attr.state_checked}, onTrack);
        track.addState(new int[]{}, offTrack);
        sw.setTrackDrawable(track);
        sw.setTrackTintList(null);

        GradientDrawable thumb = new GradientDrawable();
        thumb.setShape(GradientDrawable.OVAL);
        thumb.setColor(Color.WHITE);
        thumb.setSize(thumbD, thumbD);
        android.graphics.drawable.LayerDrawable thumbLayer = new android.graphics.drawable.LayerDrawable(new Drawable[]{thumb});
        thumbLayer.setLayerInset(0, inset, inset, inset, inset);
        sw.setThumbDrawable(thumbLayer);
        sw.setThumbTintList(null);
    }

    /** Sleek Aero dropdown trigger pill sitting cleanly inside a tonal card or header. */
    LinearLayout dropdownTrigger(String initialLabel, boolean softBlue) {
        LinearLayout pill = row();
        pill.setGravity(Gravity.CENTER_VERTICAL);
        pill.setPadding(dp(10), 0, dp(7), 0);
        int bg = softBlue ? accentSurface : background;
        int fg = softBlue ? accentSoftText : ink;
        int radius = softBlue ? 14 : 8;
        Drawable face = softBlue ? background(bg, radius) : outlined(bg, line, 1f, radius);
        int rippleColor = dark ? 0x24FFFFFF : 0x141A73E8;
        pill.setBackground(new RippleDrawable(ColorStateList.valueOf(rippleColor), face, null));
        pill.setClickable(true);
        pill.setFocusable(true);
        TextView value = text(initialLabel, 12, softBlue);
        value.setTextColor(fg);
        value.setSingleLine(true);
        value.setEllipsize(android.text.TextUtils.TruncateAt.END);
        pill.addView(value, new LinearLayout.LayoutParams(-2, -2));
        pill.addView(new View(context), size(4, 1));
        pill.addView(icon("chevron_down", softBlue ? accentSoftText : secondary), size(13, 13));
        pill.setTag(value);
        return pill;
    }

    void setDropdownText(LinearLayout pill, String label) {
        if (pill != null && pill.getTag() instanceof TextView tv) tv.setText(label);
    }

    /** Compact single-row Aero dropdown setting (replaces heavy stacked SegmentedControl blocks). */
    LinearLayout dropdownRow(LinearLayout parent, String title, String subtitle, String[] options,
                             String[] optionSubtitles, int initialIndex, boolean enabled,
                             java.util.function.IntConsumer onSelect) {
        final int[] selected = {Math.max(0, Math.min(options.length - 1, initialIndex))};
        LinearLayout item = row();
        item.setPadding(dp(14), dp(8), dp(12), dp(8));
        item.setMinimumHeight(dp(44));
        LinearLayout left = column();
        left.addView(text(title, 13, false));
        if (subtitle != null && !subtitle.isEmpty()) {
            gap(left, 2);
            TextView sub = text(subtitle, 11, false);
            sub.setTextColor(mutedIcon);
            sub.setSingleLine(true);
            sub.setEllipsize(android.text.TextUtils.TruncateAt.END);
            left.addView(sub);
        }
        item.addView(left, new LinearLayout.LayoutParams(0, -2, 1));

        LinearLayout trigger = dropdownTrigger(options[selected[0]], false);
        trigger.setEnabled(enabled);
        trigger.setAlpha(enabled ? 1f : .45f);
        LinearLayout.LayoutParams tp = size(-2, 30);
        tp.setMarginStart(dp(10));
        item.addView(trigger, tp);

        Runnable open = () -> {
            if (!trigger.isEnabled()) return;
            showDropdown(trigger, options, optionSubtitles, selected[0], null, idx -> {
                selected[0] = idx;
                setDropdownText(trigger, options[idx]);
                item.setContentDescription(title + "，" + options[idx]);
                onSelect.accept(idx);
            });
        };
        trigger.setOnClickListener(v -> open.run());
        item.setClickable(enabled);
        item.setFocusable(enabled);
        item.setOnClickListener(v -> open.run());
        item.setContentDescription(title + "，" + options[selected[0]]);
        parent.addView(item, size(-1, -2));
        return trigger;
    }

    /** Anchored floating Aero PopupWindow dropdown menu with feather-soft zero-clip shadow and edge clamping. */
    PopupWindow showDropdown(View anchor, String[] options, String[] subtitles, int selectedIndex,
                             boolean[] destructive, java.util.function.IntConsumer onSelect) {
        LinearLayout card = column();
        card.setPadding(dp(5), dp(5), dp(5), dp(5));
        floatingCard(card, 13);
        card.setElevation(0);

        int padX = dp(22), padTop = dp(18), padBottom = dp(26);
        float shadowRadius = dpF(9.5f), shadowDy = dpF(3.5f), cornerR = dpF(13f);
        int shadowColor = dark ? 0x70000000 : 0x1E0F172A;

        FrameLayout wrapper = new FrameLayout(context) {
            private final Paint shadowPaint = new Paint(Paint.ANTI_ALIAS_FLAG);
            private final RectF cardRect = new RectF();
            {
                setWillNotDraw(false);
                if (android.os.Build.VERSION.SDK_INT < 28) setLayerType(View.LAYER_TYPE_SOFTWARE, null);
                shadowPaint.setStyle(Paint.Style.FILL);
                shadowPaint.setColor(floatingBg);
                shadowPaint.setShadowLayer(shadowRadius, 0f, shadowDy, shadowColor);
            }
            @Override protected void onDraw(Canvas c) {
                if (getChildCount() > 0) {
                    View child = getChildAt(0);
                    cardRect.set(child.getLeft(), child.getTop(), child.getRight(), child.getBottom());
                    c.drawRoundRect(cardRect, cornerR, cornerR, shadowPaint);
                }
            }
        };
        wrapper.setPadding(padX, padTop, padX, padBottom);
        wrapper.setClipChildren(false);
        wrapper.setClipToPadding(false);
        wrapper.addView(card, new FrameLayout.LayoutParams(-1, -2));

        PopupWindow popup = new PopupWindow(wrapper, WindowManager.LayoutParams.WRAP_CONTENT,
                WindowManager.LayoutParams.WRAP_CONTENT, true);
        popup.setBackgroundDrawable(new android.graphics.drawable.ColorDrawable(Color.TRANSPARENT));
        popup.setOutsideTouchable(true);
        popup.setElevation(0);

        for (int i = 0; i < options.length; i++) {
            final int idx = i;
            boolean active = i == selectedIndex;
            boolean danger = destructive != null && i < destructive.length && destructive[i];
            LinearLayout opt = row();
            opt.setPadding(dp(10), dp(8), dp(10), dp(8));
            opt.setMinimumHeight(dp(36));
            opt.setMinimumWidth(dp(168));
            opt.setClickable(true);
            opt.setFocusable(true);
            opt.setContentDescription(options[i]);
            if (active) {
                opt.setBackground(background(accentSurface, 8));
            } else {
                opt.setBackground(ripple(Color.TRANSPARENT, 8));
            }

            LinearLayout textCol = column();
            TextView tv = text(options[i], 13, active);
            tv.setTextColor(danger ? red : active ? accentSoftText : ink);
            tv.setSingleLine(true);
            textCol.addView(tv);
            if (subtitles != null && i < subtitles.length && subtitles[i] != null && !subtitles[i].isEmpty()) {
                gap(textCol, 2);
                TextView sub = text(subtitles[i], 10, false);
                sub.setTextColor(active ? accentSoftText : secondary);
                sub.setSingleLine(true);
                textCol.addView(sub);
            }
            opt.addView(textCol, new LinearLayout.LayoutParams(0, -2, 1));
            if (active) {
                LinearLayout.LayoutParams cp = size(14, 14);
                cp.setMarginStart(dp(10));
                opt.addView(icon("check", blue), cp);
            }
            opt.setOnClickListener(v -> {
                popup.dismiss();
                onSelect.accept(idx);
            });
            card.addView(opt, size(-1, -2));
            if (i < options.length - 1) gap(card, 2);
        }

        wrapper.measure(View.MeasureSpec.makeMeasureSpec(dp(260) + padX * 2, View.MeasureSpec.AT_MOST),
                View.MeasureSpec.makeMeasureSpec(0, View.MeasureSpec.UNSPECIFIED));
        int popW = Math.max(dp(178) + padX * 2, wrapper.getMeasuredWidth());
        int popH = wrapper.getMeasuredHeight();
        int cardH = popH - padTop - padBottom;
        popup.setWidth(popW);

        int[] loc = new int[2];
        anchor.getLocationInWindow(loc);
        android.util.DisplayMetrics dm = context.getResources().getDisplayMetrics();
        int x = loc[0] + anchor.getWidth() - popW + padX;
        x = Math.max(0, Math.min(x, dm.widthPixels - popW));
        boolean showAbove = loc[1] + anchor.getHeight() + dp(5) + cardH > dm.heightPixels - dp(92);
        int y = showAbove
                ? Math.max(0, loc[1] - dp(5) - popH + padBottom)
                : loc[1] + anchor.getHeight() + dp(5) - padTop;
        popup.showAtLocation(anchor, Gravity.NO_GRAVITY, x, y);
        return popup;
    }

    View statusDot(int color, int sizeDp) {
        View dot = new View(context);
        dot.setBackground(background(color, Math.max(4, sizeDp)));
        dot.setImportantForAccessibility(View.IMPORTANT_FOR_ACCESSIBILITY_NO);
        return dot;
    }

    Icon icon(String name, int color) { return new Icon(context, name, color); }

    void gap(LinearLayout parent, int height) { parent.addView(new View(context), new LinearLayout.LayoutParams(1, dp(height))); }

    void divider(LinearLayout parent) {
        View divider = new View(context);
        divider.setBackgroundColor(separator);
        LinearLayout.LayoutParams params = new LinearLayout.LayoutParams(-1, Math.max(1, dp(.5f)));
        params.setMarginStart(dp(14));
        params.setMarginEnd(dp(14));
        parent.addView(divider, params);
    }

    LinearLayout.LayoutParams size(int width, int height) {
        return new LinearLayout.LayoutParams(width < 0 ? width : dp(width), height < 0 ? height : dp(height));
    }

    @android.annotation.SuppressLint("ViewConstructor")
    static class Icon extends View {
        private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private String name;

        Icon(Context context, String name, int color) {
            super(context);
            this.name = name;
            paint.setColor(color);
            setImportantForAccessibility(IMPORTANT_FOR_ACCESSIBILITY_NO);
        }

        void setName(String value) { if (name.equals(value)) return; name = value; invalidate(); }

        void setColor(int color) { if (paint.getColor() != color) { paint.setColor(color); invalidate(); } }

        @Override protected void onDraw(Canvas c) {
            c.save();
            c.translate(getPaddingLeft(), getPaddingTop());
            c.scale((getWidth() - getPaddingLeft() - getPaddingRight()) / 24f,
                    (getHeight() - getPaddingTop() - getPaddingBottom()) / 24f);
            paint.setStyle(Paint.Style.STROKE);
            paint.setStrokeWidth(1.8f);
            paint.setStrokeCap(Paint.Cap.ROUND);
            paint.setStrokeJoin(Paint.Join.ROUND);
            switch (name) {
                case "plus":
                    c.drawLine(12, 5, 12, 19, paint);
                    c.drawLine(5, 12, 19, 12, paint);
                    break;
                case "more":
                    paint.setStyle(Paint.Style.FILL);
                    c.drawCircle(6, 12, 1.6f, paint);
                    c.drawCircle(12, 12, 1.6f, paint);
                    c.drawCircle(18, 12, 1.6f, paint);
                    break;
                case "signal":
                    c.drawLine(4, 19, 4, 16, paint);
                    c.drawLine(9, 19, 9, 13, paint);
                    c.drawLine(14, 19, 14, 9, paint);
                    c.drawLine(19, 19, 19, 5, paint);
                    break;
                case "settings":
                    Path gear = new Path();
                    float[] toothAngles = {-17, -10, 10, 17};
                    for (int tooth = 0; tooth < 8; tooth++) {
                        for (int corner = 0; corner < 4; corner++) {
                            double angle = Math.toRadians(tooth * 45 - 90 + toothAngles[corner]);
                            float radius = corner == 0 || corner == 3 ? 7.5f : 10f;
                            float x = 12 + radius * (float) Math.cos(angle), y = 12 + radius * (float) Math.sin(angle);
                            if (tooth == 0 && corner == 0) gear.moveTo(x, y); else gear.lineTo(x, y);
                        }
                    }
                    gear.close();
                    c.drawPath(gear, paint);
                    c.drawCircle(12, 12, 3.2f, paint);
                    break;
                case "envelope":
                    c.drawRoundRect(2, 5, 22, 19, 2, 2, paint);
                    path(c, 3, 6, 12, 13, 21, 6);
                    break;
                case "history":
                    c.drawArc(4, 4, 21, 21, 215, 315, false, paint);
                    path(c, 3, 4, 3, 10, 9, 10);
                    path(c, 12, 7, 12, 13, 16, 15);
                    break;
                case "back": path(c, 15, 4, 7, 12, 15, 20); break;
                case "chevron": path(c, 9, 5, 16, 12, 9, 19); break;
                case "chevron_down": path(c, 6, 9, 12, 15, 18, 9); break;
                case "home":
                    path(c, 2, 11, 12, 3, 22, 11);
                    path(c, 5, 9, 5, 21, 10, 21, 10, 14, 14, 14, 14, 21, 19, 21, 19, 9);
                    break;
                case "drive":
                    path(c, 2, 14, 5, 5, 19, 5, 22, 14);
                    c.drawRoundRect(2, 13, 22, 20, 2, 2, paint);
                    c.drawPoint(6, 16.5f, paint);
                    break;
                case "up": path(c, 5, 11, 12, 4, 19, 11); path(c, 12, 4, 12, 20); break;
                case "upload":
                case "download":
                    path(c, 3, 15, 3, 20, 21, 20, 21, 15);
                    path(c, 12, 3, 12, 15);
                    if (name.equals("upload")) path(c, 6, 9, 12, 3, 18, 9);
                    else path(c, 6, 9, 12, 15, 18, 9);
                    break;
                case "check": path(c, 5, 12, 10, 17, 19, 7); break;
                case "document":
                    path(c, 5, 2, 14, 2, 20, 8, 20, 22, 5, 22, 5, 2);
                    path(c, 14, 2, 14, 8, 20, 8);
                    path(c, 9, 12, 16, 12);
                    path(c, 9, 16, 14, 16);
                    break;
                case "sheet":
                    c.drawRoundRect(3, 3, 21, 21, 2, 2, paint);
                    path(c, 3, 9, 21, 9);
                    path(c, 3, 15, 21, 15);
                    path(c, 10, 9, 10, 21);
                    break;
                case "archive":
                    path(c, 3, 7, 12, 2, 21, 7, 21, 17, 12, 22, 3, 17, 3, 7, 12, 12, 21, 7);
                    path(c, 12, 12, 12, 22);
                    path(c, 7.5f, 4.5f, 16.5f, 9.5f);
                    break;
                case "photo":
                    c.drawRoundRect(2, 3, 22, 21, 2, 2, paint);
                    c.drawCircle(8, 9, 2, paint);
                    path(c, 3, 19, 9, 13, 12, 16, 17, 10, 22, 15);
                    break;
                case "film":
                    c.drawRoundRect(2, 4, 22, 20, 3, 3, paint);
                    path(c, 10, 9, 15, 12, 10, 15, 10, 9);
                    break;
                case "audiofile":
                    path(c, 9, 17, 9, 6, 20, 3, 20, 14);
                    c.drawOval(3, 15, 9, 20, paint);
                    c.drawOval(14, 12, 20, 17, paint);
                    break;
                case "rotate":
                    c.drawRoundRect(8, 5, 16, 19, 1.5f, 1.5f, paint);
                    c.drawArc(2, 2, 22, 22, 155, 105, false, paint);
                    path(c, 2, 12, 3, 16, 6, 13);
                    c.drawArc(2, 2, 22, 22, 335, 105, false, paint);
                    path(c, 18, 11, 21, 8, 22, 12);
                    break;
                case "refresh":
                    c.drawArc(4, 4, 20, 20, 35, 310, false, paint);
                    path(c, 20, 3, 20, 9, 14, 9);
                    break;
                case "close": path(c, 6, 6, 18, 18); path(c, 18, 6, 6, 18); break;
                case "arrow": path(c, 4, 12, 20, 12); path(c, 14, 6, 20, 12, 14, 18); break;
                case "keyboard_hide":
                    c.drawRoundRect(2, 2, 22, 16, 2, 2, paint);
                    for (int y = 6; y <= 9; y += 3) for (int x = 6; x <= 18; x += 4) c.drawPoint(x, y, paint);
                    c.drawLine(7, 13, 17, 13, paint);
                    path(c, 7, 20, 12, 23, 17, 20);
                    break;
                case "gamepad":
                    path(c, 2, 16, 4, 7, 7, 5, 17, 5, 20, 7, 22, 16, 20, 19, 17, 18, 14, 15, 10, 15, 7, 18, 4, 19, 2, 16);
                    path(c, 6, 10, 10, 10);
                    path(c, 8, 8, 8, 12);
                    c.drawPoint(15, 11, paint);
                    c.drawPoint(18, 9, paint);
                    break;
                case "keyboard":
                    c.drawRoundRect(2, 5, 22, 19, 3, 3, paint);
                    for (int y = 9; y <= 12; y += 3) for (int x = 6; x <= 18; x += 4) c.drawPoint(x, y, paint);
                    c.drawLine(7, 16, 17, 16, paint);
                    break;
                case "display":
                case "monitor_eye":
                    c.drawRoundRect(2, 3, 22, 17, 2, 2, paint);
                    path(c, 12, 17, 12, 21);
                    path(c, 7, 21, 17, 21);
                    if (name.equals("display")) break;
                    Path eye = new Path();
                    eye.setFillType(Path.FillType.EVEN_ODD);
                    eye.moveTo(5, 10);
                    eye.quadTo(12, 2, 19, 10);
                    eye.quadTo(12, 18, 5, 10);
                    eye.close();
                    eye.addCircle(12, 10, 2.3f, Path.Direction.CCW);
                    eye.addCircle(12, 10, 1, Path.Direction.CW);
                    paint.setStyle(Paint.Style.FILL);
                    c.drawPath(eye, paint);
                    break;
                case "sliders":
                    for (int y = 6; y <= 18; y += 6) {
                        c.drawLine(3, y, 21, y, paint);
                        c.drawCircle(y == 12 ? 15 : 8, y, 2, paint);
                    }
                    break;
                case "microphone":
                    c.drawRoundRect(9, 2, 15, 14, 3, 3, paint);
                    c.drawArc(5, 4, 19, 18, 0, 180, false, paint);
                    path(c, 12, 18, 12, 22);
                    path(c, 8, 22, 16, 22);
                    break;
                case "audio":
                    path(c, 3, 9, 7, 9, 12, 4, 12, 20, 7, 15, 3, 15, 3, 9);
                    c.drawArc(10, 5, 21, 19, -65, 130, false, paint);
                    break;
                case "mouse":
                    c.drawRoundRect(5, 2, 19, 22, 7, 7, paint);
                    path(c, 12, 3, 12, 10);
                    break;
                case "invert_wheel":
                    c.drawRoundRect(1, 3, 13, 21, 6, 6, paint);
                    path(c, 7, 6, 7, 10);
                    path(c, 19, 4, 19, 20);
                    path(c, 16, 7, 19, 4, 22, 7);
                    path(c, 16, 17, 19, 20, 22, 17);
                    break;
                case "cursor_lock":
                    path(c, 1, 2, 13, 10, 7, 11, 10, 17, 7, 18.5f, 4, 12, 1, 16, 1, 2);
                    c.drawRoundRect(12.5f, 16, 20, 22, 1.5f, 1.5f, paint);
                    break;
                case "cursor_shackle":
                    c.drawLine(14, 16, 14, 12.5f, paint);
                    c.drawArc(14, 10.25f, 18.5f, 14.75f, 180, 180, false, paint);
                    c.drawLine(18.5f, 12.5f, 18.5f, 16, paint);
                    break;
                case "folder": path(c, 2, 19, 2, 5, 9, 5, 12, 8, 22, 8, 22, 19, 2, 19); break;
                case "chart":
                    path(c, 3, 3, 3, 21, 22, 21);
                    path(c, 7, 17, 7, 13);
                    path(c, 12, 17, 12, 8);
                    path(c, 18, 17, 18, 4);
                    break;
                case "lock":
                    c.drawRoundRect(5, 10, 19, 22, 2, 2, paint);
                    c.drawArc(8, 2, 16, 15, 180, 180, false, paint);
                    c.drawPoint(12, 16, paint);
                    break;
                case "key":
                    c.drawCircle(8, 10, 3.5f, paint);
                    path(c, 11, 12.5f, 20, 21);
                    path(c, 16, 17, 18.5f, 14.5f);
                    path(c, 18.5f, 19.5f, 21, 17);
                    break;
                case "unlock":
                    c.drawRoundRect(5, 10, 19, 22, 2, 2, paint);
                    c.drawArc(8, 2, 16, 15, 180, 150, false, paint);
                    c.drawPoint(12, 16, paint);
                    break;
                case "clipboard":
                    c.drawRoundRect(4, 4, 20, 22, 2, 2, paint);
                    c.drawRoundRect(8, 2, 16, 7, 2, 2, paint);
                    break;
                case "eye":
                    path(c, 2, 12, 6, 7, 12, 5, 18, 7, 22, 12, 18, 17, 12, 19, 6, 17, 2, 12);
                    c.drawCircle(12, 12, 3, paint);
                    break;
                case "eye_off":
                    Path hiddenEye = new Path();
                    hiddenEye.moveTo(10, 5);
                    hiddenEye.cubicTo(15, 4, 19, 8, 22, 12);
                    hiddenEye.quadTo(20.4f, 14.7f, 18, 17);
                    hiddenEye.moveTo(6, 6);
                    hiddenEye.quadTo(3.5f, 8.5f, 2, 12);
                    hiddenEye.cubicTo(7, 20, 13, 21, 18, 17);
                    hiddenEye.moveTo(10, 10);
                    hiddenEye.cubicTo(8, 13, 11, 16, 14, 14);
                    c.drawPath(hiddenEye, paint);
                    path(c, 3, 3, 21, 21);
                    break;
                default:
                    c.drawCircle(12, 12, 9, paint);
                    path(c, 12, 10, 12, 17);
                    c.drawPoint(12, 6, paint);
            }
            c.restore();
        }

        private void path(Canvas c, float... values) {
            Path p = new Path();
            p.moveTo(values[0], values[1]);
            for (int i = 2; i < values.length; i += 2) p.lineTo(values[i], values[i + 1]);
            c.drawPath(p, paint);
        }
    }

    /** Pixel-crisp Aero capsule switch (36x20dp pill + 15dp centered floating white dot, uniform 2.5dp inset). */
    @android.annotation.SuppressLint("ViewConstructor")
    static final class AeroSwitch extends CompoundButton {
        private final MobileUi ui;
        private final Paint paint = new Paint(Paint.ANTI_ALIAS_FLAG);
        private final RectF trackRect = new RectF();
        private final float trackW, trackH, inset, thumbR;
        private float progress;
        private android.animation.ValueAnimator animator;

        AeroSwitch(Context context, MobileUi ui) {
            super(context);
            this.ui = ui;
            this.trackW = ui.dpF(36f);
            this.trackH = ui.dpF(20f);
            this.inset = ui.dpF(2.5f);
            this.thumbR = (trackH - inset * 2f) / 2f;
            setButtonDrawable(null);
            setBackground(null);
            setClickable(true);
            setFocusable(true);
            setGravity(Gravity.CENTER_VERTICAL | Gravity.START);
            setTextColor(ui.ink);
            setIncludeFontPadding(false);
        }

        @Override public CharSequence getAccessibilityClassName() {
            return Switch.class.getName();
        }

        @Override public void setChecked(boolean checked) {
            boolean changed = isChecked() != checked;
            super.setChecked(checked);
            float target = checked ? 1f : 0f;
            if (ui == null) {
                progress = target;
                return;
            }
            if (animator != null) {
                animator.cancel();
                animator = null;
            }
            if (!changed || !isAttachedToWindow() || !isLaidOut()) {
                progress = target;
                invalidate();
                return;
            }
            animator = android.animation.ValueAnimator.ofFloat(progress, target);
            animator.setDuration(160);
            animator.setInterpolator(new android.view.animation.DecelerateInterpolator(1.6f));
            animator.addUpdateListener(a -> {
                progress = (float) a.getAnimatedValue();
                invalidate();
            });
            animator.start();
        }

        @Override protected void onDetachedFromWindow() {
            if (animator != null) {
                animator.cancel();
                animator = null;
            }
            super.onDetachedFromWindow();
        }

        @Override protected void onMeasure(int widthMeasureSpec, int heightMeasureSpec) {
            int minW = (int) Math.ceil(trackW) + getPaddingLeft() + getPaddingRight();
            int minH = Math.max(getSuggestedMinimumHeight(), (int) Math.ceil(trackH) + getPaddingTop() + getPaddingBottom());
            CharSequence label = getText();
            if (!android.text.TextUtils.isEmpty(label)) {
                float textW = getPaint().measureText(label, 0, label.length());
                Paint.FontMetrics fm = getPaint().getFontMetrics();
                int textH = (int) Math.ceil(fm.descent - fm.ascent);
                minW = (int) Math.ceil(textW + trackW + ui.dpF(12f)) + getPaddingLeft() + getPaddingRight();
                minH = Math.max(minH, textH + getPaddingTop() + getPaddingBottom());
            }
            setMeasuredDimension(resolveSize(minW, widthMeasureSpec), resolveSize(minH, heightMeasureSpec));
        }

        @Override protected void onDraw(Canvas c) {
            int alpha = isEnabled() ? 255 : 115;
            CharSequence label = getText();
            boolean hasText = !android.text.TextUtils.isEmpty(label);
            if (hasText) {
                android.text.TextPaint tp = getPaint();
                tp.setColor(getCurrentTextColor());
                tp.setAlpha(alpha);
                Paint.FontMetrics fm = tp.getFontMetrics();
                float baseline = getHeight() / 2f - (fm.ascent + fm.descent) / 2f;
                c.drawText(label, 0, label.length(), getPaddingLeft(), baseline, tp);
            }
            float left = hasText
                    ? getWidth() - getPaddingRight() - trackW
                    : getPaddingLeft() + (getWidth() - getPaddingLeft() - getPaddingRight() - trackW) / 2f;
            float top = getPaddingTop() + (getHeight() - getPaddingTop() - getPaddingBottom() - trackH) / 2f;
            trackRect.set(left, top, left + trackW, top + trackH);

            paint.setStyle(Paint.Style.FILL);
            paint.setColor(lerpColor(ui.borderStrong, ui.primaryFill, progress));
            if (alpha < 255) paint.setAlpha((paint.getAlpha() * alpha) / 255);
            c.drawRoundRect(trackRect, trackH / 2f, trackH / 2f, paint);

            float cx = left + inset + thumbR + (trackW - inset * 2f - thumbR * 2f) * progress;
            float cy = top + trackH / 2f;
            paint.setColor(ui.dark ? 0x36000000 : 0x180F172A);
            if (alpha < 255) paint.setAlpha((paint.getAlpha() * alpha) / 255);
            c.drawCircle(cx, cy + ui.dpF(0.6f), thumbR + ui.dpF(0.25f), paint);

            paint.setColor(Color.WHITE);
            paint.setAlpha(alpha);
            c.drawCircle(cx, cy, thumbR, paint);
        }

        private static int lerpColor(int a, int b, float t) {
            int ca = Math.round(Color.alpha(a) + (Color.alpha(b) - Color.alpha(a)) * t);
            int cr = Math.round(Color.red(a) + (Color.red(b) - Color.red(a)) * t);
            int cg = Math.round(Color.green(a) + (Color.green(b) - Color.green(a)) * t);
            int cb = Math.round(Color.blue(a) + (Color.blue(b) - Color.blue(a)) * t);
            return Color.argb(ca, cr, cg, cb);
        }
    }
}
