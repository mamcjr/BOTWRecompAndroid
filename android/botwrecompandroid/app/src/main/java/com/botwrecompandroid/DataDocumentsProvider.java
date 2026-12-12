// The game's data folder (<external files>: v190/save, cache/spirv, the pipeline cache, mods...) in the system's Files app and
// in any file picker (#711, #600, #589). On Android 13+ Android/data/<package>/ is out of reach of the file managers
// (HyperOS especially), so the app offers it itself as a documents provider, no root needed.
// - one root, the folder the game uses (getExternalFilesDir); a document id is its path below the root, behind "root";
// - an id that lands outside the root after getCanonicalPath (".." or a symlink out) is refused;
// - browse, read, write, create, delete, rename and move; the authority is <package>.documents (the spoof APK has
//   another package name, so it is built from the running package).
package com.botwrecompandroid;

import android.content.Context;
import android.content.pm.ProviderInfo;
import android.database.Cursor;
import android.database.MatrixCursor;
import android.net.Uri;
import android.os.CancellationSignal;
import android.os.ParcelFileDescriptor;
import android.provider.DocumentsContract;
import android.provider.DocumentsContract.Document;
import android.provider.DocumentsContract.Root;
import android.provider.DocumentsProvider;
import android.webkit.MimeTypeMap;

import java.io.File;
import java.io.FileNotFoundException;
import java.io.IOException;
import java.util.Locale;

public class DataDocumentsProvider extends DocumentsProvider {
    private static final String ROOT_ID = "botw";
    private static final String ROOT_DOC = "root";
    private static final String[] ROOT_COLUMNS = {
        Root.COLUMN_ROOT_ID, Root.COLUMN_FLAGS, Root.COLUMN_ICON, Root.COLUMN_TITLE, Root.COLUMN_SUMMARY,
        Root.COLUMN_DOCUMENT_ID,
    };
    private static final String[] DOC_COLUMNS = {
        Document.COLUMN_DOCUMENT_ID, Document.COLUMN_DISPLAY_NAME, Document.COLUMN_MIME_TYPE, Document.COLUMN_SIZE,
        Document.COLUMN_LAST_MODIFIED, Document.COLUMN_FLAGS,
    };

    private String authority;

    @Override
    public void attachInfo(Context context, ProviderInfo info) {
        super.attachInfo(context, info);
        authority = info != null && info.authority != null ? info.authority : context.getPackageName() + ".documents";
    }

    @Override
    public boolean onCreate() {
        return true;
    }

    // The root folder (created if missing, as the game would)
    private File rootDir() throws FileNotFoundException {
        File dir = getContext().getExternalFilesDir(null);
        if (dir == null) {
            throw new FileNotFoundException("no external files dir");
        }
        //noinspection ResultOfMethodCallIgnored
        dir.mkdirs();
        return dir;
    }

    private static boolean inside(File root, File file) throws IOException {
        String r = root.getCanonicalPath();
        String f = file.getCanonicalPath();
        return f.equals(r) || f.startsWith(r + File.separator);
    }

    // The file of a document id; FileNotFoundException for a foreign id or one that leaves the root
    private File fileOf(String docId) throws FileNotFoundException {
        if (docId == null || !(docId.equals(ROOT_DOC) || docId.startsWith(ROOT_DOC + "/"))) {
            throw new FileNotFoundException("bad document id: " + docId);
        }
        File root = rootDir();
        String rel = docId.substring(ROOT_DOC.length());
        File file = rel.isEmpty() ? root : new File(root, rel.substring(1));
        try {
            if (!inside(root, file)) {
                throw new FileNotFoundException("outside the root: " + docId);
            }
        } catch (IOException e) {
            throw new FileNotFoundException("bad path: " + docId);
        }
        return file;
    }

    private String idOf(File file) throws FileNotFoundException {
        try {
            String r = rootDir().getCanonicalPath();
            String f = file.getCanonicalPath();
            if (f.equals(r)) {
                return ROOT_DOC;
            }
            if (!f.startsWith(r + File.separator)) {
                throw new FileNotFoundException("outside the root: " + f);
            }
            return ROOT_DOC + "/" + f.substring(r.length() + 1).replace(File.separatorChar, '/');
        } catch (IOException e) {
            throw new FileNotFoundException("bad path: " + file);
        }
    }

    private static String mimeOf(File file) {
        if (file.isDirectory()) {
            return Document.MIME_TYPE_DIR;
        }
        String name = file.getName();
        int dot = name.lastIndexOf('.');
        if (dot >= 0 && dot < name.length() - 1) {
            String ext = name.substring(dot + 1).toLowerCase(Locale.ROOT);
            String mime = MimeTypeMap.getSingleton().getMimeTypeFromExtension(ext);
            if (mime != null) {
                return mime;
            }
        }
        return "application/octet-stream";
    }

    private void addRow(MatrixCursor cursor, String docId, File file) {
        int flags;
        if (file.isDirectory()) {
            flags = Document.FLAG_DIR_SUPPORTS_CREATE | Document.FLAG_SUPPORTS_DELETE | Document.FLAG_SUPPORTS_RENAME
                | Document.FLAG_SUPPORTS_MOVE;
        } else {
            flags = Document.FLAG_SUPPORTS_WRITE | Document.FLAG_SUPPORTS_DELETE | Document.FLAG_SUPPORTS_RENAME
                | Document.FLAG_SUPPORTS_MOVE;
        }
        // (the root itself cannot be renamed, moved or deleted)
        if (docId.equals(ROOT_DOC)) {
            flags = Document.FLAG_DIR_SUPPORTS_CREATE;
        }
        MatrixCursor.RowBuilder row = cursor.newRow();
        row.add(Document.COLUMN_DOCUMENT_ID, docId);
        row.add(Document.COLUMN_DISPLAY_NAME, docId.equals(ROOT_DOC) ? getContext().getApplicationInfo().loadLabel(
            getContext().getPackageManager()).toString() : file.getName());
        row.add(Document.COLUMN_MIME_TYPE, mimeOf(file));
        row.add(Document.COLUMN_SIZE, file.isDirectory() ? null : file.length());
        row.add(Document.COLUMN_LAST_MODIFIED, file.lastModified());
        row.add(Document.COLUMN_FLAGS, flags);
    }

    private static String[] columns(String[] projection, String[] all) {
        return projection != null ? projection : all;
    }

    private void notifyChildren(String parentId) {
        getContext().getContentResolver().notifyChange(DocumentsContract.buildChildDocumentsUri(authority, parentId), null);
    }

    private String parentIdOf(String docId) {
        int slash = docId.lastIndexOf('/');
        return slash < 0 ? ROOT_DOC : docId.substring(0, slash);
    }

    @Override
    public Cursor queryRoots(String[] projection) throws FileNotFoundException {
        MatrixCursor cursor = new MatrixCursor(columns(projection, ROOT_COLUMNS));
        Context context = getContext();
        MatrixCursor.RowBuilder row = cursor.newRow();
        row.add(Root.COLUMN_ROOT_ID, ROOT_ID);
        row.add(Root.COLUMN_FLAGS, Root.FLAG_SUPPORTS_CREATE | Root.FLAG_SUPPORTS_IS_CHILD | Root.FLAG_LOCAL_ONLY);
        row.add(Root.COLUMN_ICON, context.getApplicationInfo().icon);
        row.add(Root.COLUMN_TITLE, context.getApplicationInfo().loadLabel(context.getPackageManager()).toString());
        row.add(Root.COLUMN_SUMMARY, "Game data: saves, mods, shader cache");
        row.add(Root.COLUMN_DOCUMENT_ID, ROOT_DOC);
        return cursor;
    }

    @Override
    public Cursor queryDocument(String documentId, String[] projection) throws FileNotFoundException {
        File file = fileOf(documentId);
        if (!file.exists()) {
            throw new FileNotFoundException("no such document: " + documentId);
        }
        MatrixCursor cursor = new MatrixCursor(columns(projection, DOC_COLUMNS));
        addRow(cursor, documentId, file);
        return cursor;
    }

    @Override
    public Cursor queryChildDocuments(String parentDocumentId, String[] projection, String sortOrder)
        throws FileNotFoundException {
        File dir = fileOf(parentDocumentId);
        if (!dir.isDirectory()) {
            throw new FileNotFoundException("not a folder: " + parentDocumentId);
        }
        MatrixCursor cursor = new MatrixCursor(columns(projection, DOC_COLUMNS));
        File[] children = dir.listFiles();
        if (children != null) {
            for (File child : children) {
                // (a link that leads out of the root is left out of the list)
                try {
                    addRow(cursor, idOf(child), child);
                } catch (FileNotFoundException ignored) {
                    // not shown
                }
            }
        }
        return cursor;
    }

    @Override
    public ParcelFileDescriptor openDocument(String documentId, String mode, CancellationSignal signal)
        throws FileNotFoundException {
        File file = fileOf(documentId);
        if (file.isDirectory()) {
            throw new FileNotFoundException("a folder: " + documentId);
        }
        int pfdMode = ParcelFileDescriptor.parseMode(mode);
        boolean writes = mode.contains("w") || mode.contains("a");
        ParcelFileDescriptor pfd = ParcelFileDescriptor.open(file, pfdMode);
        if (writes) {
            // (the writer's close does not tell us; the folder's listing is refreshed when the file was new or is cut)
            notifyChildren(parentIdOf(documentId));
        }
        return pfd;
    }

    @Override
    public String createDocument(String parentDocumentId, String mimeType, String displayName)
        throws FileNotFoundException {
        File parent = fileOf(parentDocumentId);
        if (!parent.isDirectory()) {
            throw new FileNotFoundException("not a folder: " + parentDocumentId);
        }
        String name = new File(displayName).getName();
        if (name.isEmpty() || name.equals(".") || name.equals("..")) {
            throw new FileNotFoundException("bad name: " + displayName);
        }
        File file = uniqueIn(parent, name);
        try {
            boolean ok = Document.MIME_TYPE_DIR.equals(mimeType) ? file.mkdir() : file.createNewFile();
            if (!ok) {
                throw new FileNotFoundException("could not create " + file);
            }
        } catch (IOException e) {
            throw new FileNotFoundException("could not create " + file + ": " + e.getMessage());
        }
        String id = idOf(file);
        notifyChildren(parentDocumentId);
        return id;
    }

    // "x (1)" (before the extension of a file) when the name is taken
    private static File uniqueIn(File parent, String name) {
        File file = new File(parent, name);
        if (!file.exists()) {
            return file;
        }
        int dot = name.lastIndexOf('.');
        String base = dot > 0 ? name.substring(0, dot) : name;
        String ext = dot > 0 ? name.substring(dot) : "";
        for (int n = 1; ; n++) {
            file = new File(parent, base + " (" + n + ")" + ext);
            if (!file.exists()) {
                return file;
            }
        }
    }

    private static boolean deleteTree(File file) {
        // (a symlink is unlinked, not followed)
        try {
            if (file.isDirectory() && file.getCanonicalPath().equals(file.getAbsolutePath())) {
                File[] children = file.listFiles();
                if (children != null) {
                    for (File child : children) {
                        deleteTree(child);
                    }
                }
            }
        } catch (IOException ignored) {
            // just try the delete
        }
        return file.delete();
    }

    @Override
    public void deleteDocument(String documentId) throws FileNotFoundException {
        if (documentId.equals(ROOT_DOC)) {
            throw new FileNotFoundException("the root stays");
        }
        File file = fileOf(documentId);
        if (!file.exists() && !isLink(file)) {
            throw new FileNotFoundException("no such document: " + documentId);
        }
        if (!deleteTree(file)) {
            throw new FileNotFoundException("could not delete " + documentId);
        }
        notifyChildren(parentIdOf(documentId));
    }

    private static boolean isLink(File file) {
        return java.nio.file.Files.isSymbolicLink(file.toPath());
    }

    @Override
    public String renameDocument(String documentId, String displayName) throws FileNotFoundException {
        if (documentId.equals(ROOT_DOC)) {
            throw new FileNotFoundException("the root stays");
        }
        File file = fileOf(documentId);
        String name = new File(displayName).getName();
        if (name.isEmpty() || name.equals(".") || name.equals("..")) {
            throw new FileNotFoundException("bad name: " + displayName);
        }
        File target = uniqueIn(file.getParentFile(), name);
        if (!file.renameTo(target)) {
            throw new FileNotFoundException("could not rename " + documentId);
        }
        notifyChildren(parentIdOf(documentId));
        return idOf(target);
    }

    @Override
    public String moveDocument(String sourceDocumentId, String sourceParentDocumentId, String targetParentDocumentId)
        throws FileNotFoundException {
        File file = fileOf(sourceDocumentId);
        File target = fileOf(targetParentDocumentId);
        if (!target.isDirectory()) {
            throw new FileNotFoundException("not a folder: " + targetParentDocumentId);
        }
        if (isChildDocument(sourceDocumentId, targetParentDocumentId) || sourceDocumentId.equals(targetParentDocumentId)) {
            throw new FileNotFoundException("cannot move a folder into itself");
        }
        File dest = uniqueIn(target, file.getName());
        if (!file.renameTo(dest)) {
            throw new FileNotFoundException("could not move " + sourceDocumentId);
        }
        notifyChildren(parentIdOf(sourceDocumentId));
        notifyChildren(targetParentDocumentId);
        return idOf(dest);
    }

    @Override
    public boolean isChildDocument(String parentDocumentId, String documentId) {
        try {
            File parent = fileOf(parentDocumentId);
            File child = fileOf(documentId);
            String p = parent.getCanonicalPath();
            return child.getCanonicalPath().startsWith(p + File.separator);
        } catch (IOException e) {
            return false;
        }
    }

    @Override
    public String getDocumentType(String documentId) throws FileNotFoundException {
        return mimeOf(fileOf(documentId));
    }
}
