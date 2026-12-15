package cn.crossdesk.mobile;

import android.content.res.ColorStateList;
import android.graphics.Color;
import android.graphics.drawable.RippleDrawable;
import android.view.Gravity;
import android.view.View;
import android.widget.LinearLayout;
import android.widget.TextView;
import java.util.Locale;
import java.util.Objects;

/** Shared visuals for remote entries and transfer history. */
final class FileUi {
    private FileUi() {}

    static int tint(int color) { return (color & 0x00FFFFFF) | 0x1B000000; }
    static int teal(MobileUi ui) { return ui.dark ? 0xFF65DDCD : 0xFF087D78; }

    static final class Badge extends MobileUi.Icon {
        private final MobileUi ui;
        private String extension;

        Badge(MobileUi ui, int size) {
            super(ui.context, "document", ui.secondary);
            this.ui = ui;
            setLayoutParams(ui.size(size, size));
            int inset = ui.dp((size - 21) / 2f);
            setPadding(inset, inset, inset, inset);
        }

        void bind(String name, boolean directory) {
            int dot = name.lastIndexOf('.');
            String ext = directory ? null : dot <= 0 ? "" : name.substring(dot + 1).toLowerCase(Locale.ROOT);
            if (getBackground() != null && Objects.equals(ext, extension)) return;
            extension = ext;
            if (directory) style("folder", ui.dark ? 0xFFFFC663 : 0xFFBE7807);
            else switch (ext) {
                case "pdf" -> style("document", ui.dark ? 0xFFFF9891 : 0xFFDB453B);
                case "doc", "docx", "txt", "md", "rtf", "odt" -> style("document", ui.blue);
                case "xls", "xlsx", "csv", "ods" -> style("sheet", ui.dark ? 0xFF78DDA6 : 0xFF16844D);
                case "zip", "rar", "7z", "tar", "gz" -> style("archive", ui.dark ? 0xFFFFBA76 : 0xFFCE6B17);
                case "jpg", "jpeg", "png", "gif", "webp", "heic", "svg" -> style("photo", teal(ui));
                case "mp4", "mov", "mkv", "avi", "webm" -> style("film", ui.dark ? 0xFFBEA3FF : 0xFF8050DB);
                case "mp3", "wav", "aac", "m4a", "flac" -> style("audiofile", ui.dark ? 0xFFFFA5CD : 0xFFC44482);
                default -> style("document", ui.secondary);
            }
        }

        private void style(String icon, int color) {
            setName(icon);
            setColor(color);
            setBackground(ui.background(tint(color), 10));
        }
    }

    static View button(MobileUi ui, String icon, String label, int color, int fill, Runnable action) {
        boolean compact = fill == Color.TRANSPARENT;
        int iconSize = compact ? 17 : 20;
        LinearLayout button = ui.row();
        button.setGravity(Gravity.CENTER);
        int pad = ui.dp(compact ? 2 : 4);
        button.setPadding(pad, 0, pad, 0);
        button.setBackground(new RippleDrawable(ColorStateList.valueOf(tint(color)), ui.background(fill, 12), null));
        button.addView(ui.icon(icon, color), ui.size(iconSize, iconSize));
        TextView text = ui.text(label, 14, true);
        text.setPaddingRelative(ui.dp(compact ? 4 : 6), 0, 0, 0);
        text.setGravity(Gravity.CENTER);
        text.setTextColor(color);
        text.setMaxLines(compact && label.length() <= 6 ? 1 : 2);
        text.setAutoSizeTextTypeUniformWithConfiguration(10, compact ? 12 : 14, 1, android.util.TypedValue.COMPLEX_UNIT_SP);
        button.addView(text, ui.size(-2, -1));
        button.setFocusable(true);
        button.setContentDescription(label);
        button.setAccessibilityDelegate(new View.AccessibilityDelegate() {
            @Override public void onInitializeAccessibilityNodeInfo(View host, android.view.accessibility.AccessibilityNodeInfo info) {
                super.onInitializeAccessibilityNodeInfo(host, info);
                info.setClassName("android.widget.Button");
            }
        });
        button.setOnClickListener(v -> action.run());
        return button;
    }
}
