package cn.crossdesk.mobile;

import android.content.Context;
import android.graphics.*;
import android.view.View;

/** Vector line icons drawn in a local 24 by 24 coordinate space. */
final class DeskIcons {
    static final int OPTIONS = 0, KEYBOARD = 1, DESKTOP = 2, WINDOWS = 3, KEYCAP = 4;
    private final Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Path path = new Path();

    DeskIcons() {
        p.setStrokeCap(Paint.Cap.ROUND);
        p.setStrokeJoin(Paint.Join.ROUND);
    }

    void icon(Canvas c, int id, float cx, float cy, float size, int color) {
        int saved = c.save();
        c.translate(cx, cy);
        c.scale(size / 24f, size / 24f);
        c.translate(-12, -12);
        p.setColor(color);
        p.setStyle(Paint.Style.STROKE);
        p.setStrokeWidth(1.8f);
        switch (id) {
            case OPTIONS:
                for (int i = 0; i < 2; i++) {
                    float y = 1.7f + 12.6f * i;
                    p.setStyle(Paint.Style.STROKE);
                    c.drawRoundRect(1.8f, y, 22.2f, y + 8, 4, 4, p);
                    p.setStyle(Paint.Style.FILL);
                    c.drawCircle(i == 0 ? 6.1f : 17.9f, y + 4, 2.15f, p);
                }
                break;
            case KEYBOARD:
                c.drawRoundRect(1.5f, 3.5f, 22.5f, 20.5f, 3, 3, p);
                p.setStyle(Paint.Style.FILL);
                for (int i = 0; i < 4; i++)
                    for (int j = 0; j < 3; j++) {
                        if (j == 2 && (i == 1 || i == 2)) continue;
                        c.drawCircle(5.8f + 4.1f * i, 8 + 4 * j, 1.17f, p);
                    }
                c.drawRoundRect(8.7f, 14.9f, 15.3f, 17.1f, 1, 1, p);
                break;
            case DESKTOP:
                c.drawRoundRect(1.6f, 2.5f, 22.4f, 18.2f, 2.5f, 2.5f, p);
                c.drawLine(5.5f, 22, 18.5f, 22, p);
                p.setStyle(Paint.Style.FILL);
                for (int i = 0; i < 5; i++)
                    c.drawCircle(6 + 4 * (i % 2), 6.5f + 4 * (i / 2), 1.15f, p);
                break;
            case WINDOWS:
                c.drawRoundRect(2, 4, 22, 20, 1.4f, 1.4f, p);
                c.drawLine(2, 13.5f, 22, 13.5f, p);
                c.drawLine(15.4f, 4, 15.4f, 20, p);
                c.drawLine(8.7f, 13.5f, 8.7f, 20, p);
                break;
            case KEYCAP:
                p.setStrokeWidth(1.12f);
                c.drawRoundRect(1, 4.5f, 23, 19.5f, 2.5f, 2.5f, p);
                for (int i = 0; i < 4; i++) c.drawLine(4 + 4.7f * i, 9.5f, 6 + 4.7f * i, 9.5f, p);
                c.drawLine(4, 14.5f, 6, 14.5f, p);
                c.drawLine(8.2f, 14.5f, 15.8f, 14.5f, p);
                c.drawLine(18, 14.5f, 20, 14.5f, p);
                break;
        }
        c.restoreToCount(saved);
    }

    void mappedMouse(
            Canvas c,
            float x,
            float y,
            float r,
            int code,
            boolean held,
            int opacity,
            String name,
            int mode) {
        if (r <= 0) return;
        int save = c.save();
        c.translate(x, y);
        c.scale(r / 50f, r / 50f);
        if (opacity < 100) c.saveLayerAlpha(-52, -52, 52, 52, 255 * opacity / 100);
        p.setStyle(Paint.Style.FILL);
        p.setColor(held ? 0xc42e69bd : 0x80080e17);
        c.drawCircle(0, 0, 49, p);
        p.setStyle(Paint.Style.STROKE);
        p.setStrokeWidth(1.35f);
        p.setColor(held ? 0xff9ec9ff : 0x50ffffff);
        c.drawCircle(0, 0, 49, p);
        String caption = name;
        if (mode == KeyRunner.LOCK) caption += " 锁定";
        if (mode == KeyRunner.REPEAT) caption += " 连发";
        int iconSave = c.save();
        if (!caption.isEmpty()) {
            c.translate(0, -10);
            c.scale(.71f, .71f);
        }
        if (code <= -4) {
            p.setStyle(Paint.Style.FILL);
            p.setColor(0xffe7ecf4);
            c.drawRoundRect(-18, -37, 18, 37, 18, 18, p);
            p.setColor(held ? 0xff306eee : 0xff102b44);
            if (code == -5) c.rotate(180);
            for (int i = -1; i <= 1; i++) {
                float h = i * 18;
                path.rewind();
                path.moveTo(0, h - 7);
                path.lineTo(7.5f, h + 6);
                path.lineTo(-7.5f, h + 6);
                path.close();
                c.drawPath(path, p);
            }
        } else {
            p.setStyle(Paint.Style.FILL);
            p.setColor(0xffe4e6e9);
            path.rewind();
            path.addRoundRect(-31, -37, 31, 37, 21, 21, Path.Direction.CW);
            c.drawPath(path, p);
            int clip = c.save();
            c.clipPath(path);
            p.setColor(held ? 0xff3078ff : 0xff689ffd);
            if (code == -1) c.drawRect(-32, -38, 0, 1, p);
            if (code == -2) c.drawRect(0, -38, 32, 1, p);
            c.restoreToCount(clip);
            p.setStyle(Paint.Style.STROKE);
            p.setStrokeWidth(2.3f);
            p.setColor(0xff112436);
            c.drawLine(-31, 1, 31, 1, p);
            c.drawLine(0, -37, 0, 1, p);
            p.setStyle(Paint.Style.FILL);
            p.setColor(code == -3 ? 0xff609cff : 0xffe4e6e9);
            c.drawRoundRect(-5.4f, -28, 5.4f, -10, 5, 5, p);
            p.setStyle(Paint.Style.STROKE);
            p.setColor(0xff112436);
            c.drawRoundRect(-5.4f, -28, 5.4f, -10, 5, 5, p);
        }
        c.restoreToCount(iconSave);
        if (!caption.isEmpty()) {
            p.setStyle(Paint.Style.FILL);
            p.setColor(Color.WHITE);
            p.setTextSize(17);
            p.setTextAlign(Paint.Align.CENTER);
            if (p.measureText(caption) > 70) p.setTextSize(17 * 70 / p.measureText(caption));
            c.drawText(caption, 0, 32, p);
        }
        c.restoreToCount(save);
    }

    void auxiliary(Canvas c, float cx, float cy, float diameter, int which, boolean down) {
        int s = c.save();
        c.translate(cx, cy);
        c.scale(diameter / 100f, diameter / 100f);
        p.setStyle(Paint.Style.FILL);
        p.setColor(down ? 0x914887ee : 0x50000000);
        c.drawCircle(0, 0, 49, p);
        path.rewind();
        path.moveTo(0, -26);
        path.cubicTo(-14, -26, -19, -20, -19, -13);
        path.cubicTo(-18, -2, -23, 2, -21, 12);
        path.cubicTo(-17, 31, 17, 31, 21, 12);
        path.cubicTo(23, 2, 18, -2, 19, -13);
        path.cubicTo(19, -20, 14, -26, 0, -26);
        path.close();
        p.setColor(0xe2e9eaf0);
        c.drawPath(path, p);
        p.setColor(0xff101725);
        p.setStyle(Paint.Style.STROKE);
        p.setStrokeWidth(2.1f);
        c.drawPath(path, p);
        p.setStyle(Paint.Style.FILL);
        p.setColor(down ? 0xff155ce6 : 0xff407ff6);
        if (which == 2) c.drawRoundRect(-2.3f, -22, 2.3f, -9, 2.3f, 2.3f, p);
        else {
            if (which == 1) c.scale(-1, 1);
            path.rewind();
            path.moveTo(-16, -12);
            path.quadTo(-16, -20, -5, -22);
            path.quadTo(-2, -23, -2, -19);
            path.lineTo(-2, -11);
            path.quadTo(-2, -8, -5, -8);
            path.lineTo(-13, -8);
            path.quadTo(-16, -8, -16, -12);
            c.drawPath(path, p);
        }
        c.restoreToCount(s);
    }

    static final class Orb extends View {
        private final DeskIcons icons = new DeskIcons();
        private final Paint p = new Paint(Paint.ANTI_ALIAS_FLAG);

        Orb(Context c) {
            super(c);
        }

        @Override
        protected void onDraw(Canvas c) {
            float x = getWidth() / 2f, y = getHeight() / 2f, r = Math.min(x, y);
            p.setColor(0x76101826);
            c.drawCircle(x, y, r, p);
            p.setColor(0x25ffffff);
            c.drawCircle(x, y, r * .80f, p);
            icons.icon(c, OPTIONS, x, y, r * .96f, 0xffe1ecf7);
        }
    }
}
