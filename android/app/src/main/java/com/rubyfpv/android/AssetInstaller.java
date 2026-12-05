package com.rubyfpv.android;

import android.content.Context;
import android.content.pm.PackageInfo;
import android.content.res.AssetManager;
import android.util.Log;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;

/**
 * Copies Ruby's UI resources (packaged as assets/ruby_res) to
 * <filesDir>/ruby/res, where the Ruby code loads them from ("res/..." relative
 * to its working directory). Done again whenever the app is updated.
 */
final class AssetInstaller {
    private static final String TAG = "RubyAssets";
    private static final String ASSET_DIR = "ruby_res";

    private AssetInstaller() {}

    static void installIfNeeded(Context context) throws IOException {
        File rubyRoot = new File(context.getFilesDir(), "ruby");
        File resDir = new File(rubyRoot, "res");
        File stamp = new File(rubyRoot, ".res_version");
        String version = currentVersion(context);
        if (stamp.exists() && resDir.isDirectory()) {
            String installed = new String(Files.readAllBytes(stamp.toPath()), StandardCharsets.UTF_8).trim();
            if (installed.equals(version)) {
                return;
            }
        }
        if (!resDir.isDirectory() && !resDir.mkdirs()) {
            throw new IOException("Cannot create " + resDir);
        }
        int count = copyTree(context.getAssets(), ASSET_DIR, resDir, new byte[64 * 1024]);
        try (OutputStream out = new FileOutputStream(stamp)) {
            out.write(version.getBytes(StandardCharsets.UTF_8));
        }
        Log.i(TAG, "Installed " + count + " resource files to " + resDir);
    }

    /** Copies the asset folder {@code assetPath} into {@code dest}; returns the file count. */
    private static int copyTree(AssetManager assets, String assetPath, File dest, byte[] buffer) throws IOException {
        String[] names = assets.list(assetPath);
        if (names == null || names.length == 0) {
            // A file (asset folders are never empty).
            try (InputStream in = assets.open(assetPath);
                 OutputStream out = new FileOutputStream(dest)) {
                int n;
                while ((n = in.read(buffer)) > 0) {
                    out.write(buffer, 0, n);
                }
            }
            return 1;
        }
        if (!dest.isDirectory() && !dest.mkdirs()) {
            throw new IOException("Cannot create " + dest);
        }
        int count = 0;
        for (String name : names) {
            count += copyTree(assets, assetPath + "/" + name, new File(dest, name), buffer);
        }
        return count;
    }

    private static String currentVersion(Context context) {
        try {
            PackageInfo info = context.getPackageManager().getPackageInfo(context.getPackageName(), 0);
            return info.getLongVersionCode() + "-" + info.lastUpdateTime;
        } catch (Exception e) {
            return "unknown";
        }
    }
}
