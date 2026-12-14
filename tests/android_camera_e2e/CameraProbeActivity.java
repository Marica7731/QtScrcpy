package org.qtscrcpy.cameraprobe;

import android.Manifest;
import android.app.Activity;
import android.content.BroadcastReceiver;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.pm.PackageManager;
import android.graphics.ImageFormat;
import android.hardware.camera2.CameraAccessException;
import android.hardware.camera2.CameraCaptureSession;
import android.hardware.camera2.CameraCharacteristics;
import android.hardware.camera2.CameraDevice;
import android.hardware.camera2.CameraManager;
import android.hardware.camera2.CaptureRequest;
import android.hardware.camera2.params.StreamConfigurationMap;
import android.media.Image;
import android.media.ImageReader;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.HandlerThread;
import android.os.SystemClock;
import android.util.Base64;
import android.util.Log;
import android.util.Size;
import android.view.View;
import android.view.WindowManager;

import java.io.BufferedWriter;
import java.io.FileOutputStream;
import java.io.OutputStreamWriter;
import java.nio.ByteBuffer;
import java.nio.charset.StandardCharsets;
import java.util.Collections;
import java.util.Locale;

/** Camera2 frame probe used only by the opt-in GitHub Emulator E2E workflow. */
public final class CameraProbeActivity extends Activity {
    private static final String TAG = "QtScrcpyCameraProbe";
    private static final String ACTION_MARK = "org.qtscrcpy.cameraprobe.MARK";
    private static final int REQUEST_CAMERA = 42;
    private static final int GRID_WIDTH = 32;
    private static final int GRID_HEIGHT = 32;

    private final Object outputLock = new Object();
    private BufferedWriter output;
    private HandlerThread cameraThread;
    private Handler cameraHandler;
    private ImageReader imageReader;
    private CameraDevice cameraDevice;
    private CameraCaptureSession captureSession;
    private boolean receiverRegistered;

    private final BroadcastReceiver markerReceiver = new BroadcastReceiver() {
        @Override
        public void onReceive(Context context, Intent intent) {
            String label = intent.getStringExtra("label");
            if (label != null && label.matches("[a-zA-Z0-9_-]{1,40}")) {
                writeRecord(String.format(Locale.ROOT, "M,%s,%d", label,
                        SystemClock.elapsedRealtime()));
            }
        }
    };

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        setContentView(new View(this));
        try {
            output = new BufferedWriter(new OutputStreamWriter(
                    new FileOutputStream(getFilesDir().toString() + "/camera-probe.csv", false),
                    StandardCharsets.US_ASCII));
        } catch (Exception e) {
            Log.e(TAG, "Could not create probe output", e);
            finish();
            return;
        }

        IntentFilter filter = new IntentFilter(ACTION_MARK);
        if (Build.VERSION.SDK_INT >= 33) {
            registerReceiver(markerReceiver, filter, Context.RECEIVER_EXPORTED);
        } else {
            registerReceiver(markerReceiver, filter);
        }
        receiverRegistered = true;
        cameraThread = new HandlerThread("QtScrcpyCameraProbe");
        cameraThread.start();
        cameraHandler = new Handler(cameraThread.getLooper());

        if (checkSelfPermission(Manifest.permission.CAMERA) == PackageManager.PERMISSION_GRANTED) {
            openCamera();
        } else {
            requestPermissions(new String[]{Manifest.permission.CAMERA}, REQUEST_CAMERA);
        }
    }

    @Override
    public void onRequestPermissionsResult(int requestCode, String[] permissions, int[] grantResults) {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults);
        if (requestCode == REQUEST_CAMERA && grantResults.length > 0 &&
                grantResults[0] == PackageManager.PERMISSION_GRANTED) {
            openCamera();
        } else if (requestCode == REQUEST_CAMERA) {
            writeRecord("E,camera_permission_denied");
            finish();
        }
    }

    private void openCamera() {
        try {
            CameraManager manager = (CameraManager) getSystemService(Context.CAMERA_SERVICE);
            String cameraId = null;
            StreamConfigurationMap streamMap = null;
            for (String candidate : manager.getCameraIdList()) {
                CameraCharacteristics characteristics = manager.getCameraCharacteristics(candidate);
                Integer facing = characteristics.get(CameraCharacteristics.LENS_FACING);
                if (facing != null && facing == CameraCharacteristics.LENS_FACING_BACK) {
                    cameraId = candidate;
                    streamMap = characteristics.get(CameraCharacteristics.SCALER_STREAM_CONFIGURATION_MAP);
                    break;
                }
            }
            if (cameraId == null || streamMap == null) {
                writeRecord("E,back_camera_unavailable");
                finish();
                return;
            }

            Size selected = null;
            Size[] sizes = streamMap.getOutputSizes(ImageFormat.YUV_420_888);
            if (sizes != null) {
                for (Size size : sizes) {
                    if (size.getWidth() >= 320 && size.getHeight() >= 240 &&
                            (selected == null || size.getWidth() * size.getHeight() <
                                    selected.getWidth() * selected.getHeight())) {
                        selected = size;
                    }
                }
            }
            if (selected == null && sizes != null && sizes.length > 0) {
                selected = sizes[0];
            }
            if (selected == null) {
                writeRecord("E,yuv_output_unavailable");
                finish();
                return;
            }

            imageReader = ImageReader.newInstance(selected.getWidth(), selected.getHeight(),
                    ImageFormat.YUV_420_888, 4);
            imageReader.setOnImageAvailableListener(new ImageReader.OnImageAvailableListener() {
                @Override
                public void onImageAvailable(ImageReader reader) {
                    CameraProbeActivity.this.onImageAvailable(reader);
                }
            }, cameraHandler);
            writeRecord(String.format(Locale.ROOT, "R,%s,%d,%d,%d", cameraId,
                    selected.getWidth(), selected.getHeight(), SystemClock.elapsedRealtime()));
            manager.openCamera(cameraId, new CameraDevice.StateCallback() {
                @Override
                public void onOpened(CameraDevice camera) {
                    cameraDevice = camera;
                    createSession();
                }

                @Override
                public void onDisconnected(CameraDevice camera) {
                    writeRecord("E,camera_disconnected");
                    camera.close();
                }

                @Override
                public void onError(CameraDevice camera, int error) {
                    writeRecord("E,camera_error_" + error);
                    camera.close();
                    finish();
                }
            }, cameraHandler);
        } catch (SecurityException | CameraAccessException e) {
            writeRecord("E,camera_open_failed");
            Log.e(TAG, "Could not open camera", e);
            finish();
        }
    }

    private void createSession() {
        try {
            cameraDevice.createCaptureSession(Collections.singletonList(imageReader.getSurface()),
                    new CameraCaptureSession.StateCallback() {
                        @Override
                        public void onConfigured(CameraCaptureSession session) {
                            captureSession = session;
                            try {
                                CaptureRequest.Builder request = cameraDevice.createCaptureRequest(
                                        CameraDevice.TEMPLATE_PREVIEW);
                                request.addTarget(imageReader.getSurface());
                                request.set(CaptureRequest.CONTROL_MODE,
                                        CaptureRequest.CONTROL_MODE_AUTO);
                                session.setRepeatingRequest(request.build(), null, cameraHandler);
                                writeRecord("S,streaming," + SystemClock.elapsedRealtime());
                            } catch (CameraAccessException e) {
                                writeRecord("E,capture_request_failed");
                                Log.e(TAG, "Could not start camera capture", e);
                            }
                        }

                        @Override
                        public void onConfigureFailed(CameraCaptureSession session) {
                            writeRecord("E,capture_session_failed");
                        }
                    }, cameraHandler);
        } catch (CameraAccessException e) {
            writeRecord("E,capture_session_exception");
            Log.e(TAG, "Could not create camera session", e);
        }
    }

    private void onImageAvailable(ImageReader reader) {
        Image image = reader.acquireLatestImage();
        if (image == null) {
            return;
        }
        try {
            Image.Plane plane = image.getPlanes()[0];
            ByteBuffer buffer = plane.getBuffer();
            int origin = buffer.position();
            int rowStride = plane.getRowStride();
            int pixelStride = plane.getPixelStride();
            byte[] sample = new byte[GRID_WIDTH * GRID_HEIGHT];
            for (int y = 0; y < GRID_HEIGHT; y++) {
                int sourceY = y * image.getHeight() / GRID_HEIGHT;
                for (int x = 0; x < GRID_WIDTH; x++) {
                    int sourceX = x * image.getWidth() / GRID_WIDTH;
                    int offset = origin + sourceY * rowStride + sourceX * pixelStride;
                    sample[y * GRID_WIDTH + x] = buffer.get(offset);
                }
            }
            String data = Base64.encodeToString(sample, Base64.NO_WRAP);
            writeRecord(String.format(Locale.ROOT, "F,%d,%s", SystemClock.elapsedRealtime(), data));
        } catch (Exception e) {
            Log.e(TAG, "Could not sample camera frame", e);
        } finally {
            image.close();
        }
    }

    private void writeRecord(String record) {
        synchronized (outputLock) {
            if (output == null) {
                return;
            }
            try {
                output.write(record);
                output.newLine();
                output.flush();
            } catch (Exception e) {
                Log.e(TAG, "Could not write probe record", e);
            }
        }
    }

    @Override
    protected void onDestroy() {
        if (receiverRegistered) {
            unregisterReceiver(markerReceiver);
        }
        if (captureSession != null) {
            captureSession.close();
        }
        if (cameraDevice != null) {
            cameraDevice.close();
        }
        if (imageReader != null) {
            imageReader.close();
        }
        if (cameraThread != null) {
            cameraThread.quitSafely();
        }
        synchronized (outputLock) {
            if (output != null) {
                try {
                    output.close();
                } catch (Exception ignored) {
                    // The probe is disposable test infrastructure.
                }
                output = null;
            }
        }
        super.onDestroy();
    }
}
