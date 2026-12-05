package cn.crossdesk.mobile;

import android.content.ClipData;
import android.content.Intent;
import android.net.Uri;
import androidx.test.ext.junit.runners.AndroidJUnit4;
import org.junit.Test;
import org.junit.runner.RunWith;
import java.io.File;
import java.util.ArrayList;
import java.util.List;
import static org.junit.Assert.*;

@RunWith(AndroidJUnit4.class)
public class SessionFilesTest {
    private static final Uri FIRST = Uri.parse("content://documents/first");
    private static final Uri SECOND = Uri.parse("content://documents/second");
    private static final Uri THIRD = Uri.parse("content://documents/third");

    @Test public void pickerAcceptsSingleAndOrderedMultipleResults() {
        assertEquals(List.of(FIRST), new ArrayList<>(MainActivity.pickedFiles(new Intent().setData(FIRST))));
        ClipData selection = ClipData.newRawUri("first", FIRST);
        selection.addItem(new ClipData.Item(SECOND));
        Intent multiple = new Intent();
        multiple.setClipData(selection);
        assertNull(multiple.getData());
        assertEquals(List.of(FIRST, SECOND), new ArrayList<>(MainActivity.pickedFiles(multiple)));
        multiple.setData(FIRST);
        assertEquals(List.of(FIRST, SECOND), new ArrayList<>(MainActivity.pickedFiles(multiple)));
        selection.addItem(new ClipData.Item(Uri.parse("file:///private/not-selected.txt")));
        assertEquals(List.of(FIRST, SECOND), new ArrayList<>(MainActivity.pickedFiles(multiple)));
    }

    @Test public void sendsOneAtATimeAndContinuesAfterEachFailure() {
        List<Uri> started = new ArrayList<>();
        List<String> notices = new ArrayList<>();
        SessionFiles files = new SessionFiles(started::add, message -> {
            if (!message.isEmpty()) notices.add(message);
        });
        files.enqueue(List.of(FIRST, SECOND));
        files.enqueue(List.of(THIRD));
        files.transfer("one.txt", .5, true, null);
        files.transfer("incoming.txt", 1, false, new File("/received/incoming.txt"));
        assertEquals(List.of(FIRST), started);
        assertTrue(files.sendStatus().contains(L10n.format("已处理 {0}/{1} 项", 0, 3)));

        // 文件读取失败、原生启动失败和发送失败都走同一个出站终态。
        files.transfer("one.txt", -1, true, null);
        assertEquals(List.of(FIRST, SECOND), started);
        assertTrue(notices.contains(L10n.format("{0} 传输失败", "one.txt")));
        files.transfer("two.txt", -1, true, null);
        assertEquals(List.of(FIRST, SECOND, THIRD), started);
        files.transfer("three.txt", 1, true, null);
        assertTrue(files.sendStatus().contains(L10n.format("已处理 {0}/{1} 项", 3, 3)));
        assertTrue(files.sendStatus().contains(L10n.format("{0} 项失败", 2)));
        assertTrue(files.receiveStatus().contains("incoming.txt"));
    }

    @Test public void sameNameFilesKeepIndependentSaveStateAndIgnoreDuplicateCompletion() {
        SessionFiles files = new SessionFiles(uri -> {}, message -> {});
        File first = new File("/first/report.txt"), second = new File("/second/report.txt");
        files.transfer(first.getName(), 1, false, first);
        assertTrue(files.beginSave(first));
        assertFalse(files.beginSave(first));
        files.transfer(second.getName(), 1, false, second);
        files.finishSave(first, false);
        assertEquals(SessionFiles.SaveState.FAILED, files.received().get(first));
        assertEquals(SessionFiles.SaveState.READY, files.received().get(second));
        assertTrue(files.beginSave(first));
        files.finishSave(first, true);
        files.transfer(first.getName(), 1, false, first);
        assertEquals(List.of(first, second), new ArrayList<>(files.received().keySet()));
        assertEquals(SessionFiles.SaveState.SAVED, files.received().get(first));
        assertFalse(files.canSave(first));
        assertTrue(files.canSave(second));
    }

    @Test public void closingClearsPendingFiles() {
        List<Uri> started = new ArrayList<>();
        SessionFiles files = new SessionFiles(started::add, message -> {});
        files.enqueue(List.of(FIRST, SECOND));
        files.close();
        files.transfer("one.txt", 1, true, null);
        assertEquals(List.of(FIRST), started);
    }
}
