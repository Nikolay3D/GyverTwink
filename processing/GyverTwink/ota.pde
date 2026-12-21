import android.content.Context;
import java.io.BufferedReader;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.InputStream;
import java.io.InputStreamReader;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.URL;

private static final int OTA_FILE_REQUEST = 4182;
private static final int OTA_MAX_IMAGE_SIZE = 1900000;
volatile boolean otaBusy = false;
volatile int otaPercent = 0;
volatile String otaStatus = "Ready";

void selectFirmwareFile() {
  if (!found || curIP == null || curIP.length() == 0 || curIP.charAt(0) == 'n') {
    otaStatus = "Connect to ESP32 first";
    return;
  }

  Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT);
  intent.addCategory(Intent.CATEGORY_OPENABLE);
  intent.setType("*/*");
  intent.putExtra(Intent.EXTRA_MIME_TYPES, new String[] {
    "application/octet-stream", "application/x-binary", "application/bin"
  });
  otaStatus = "Choose ESP32 .bin";
  getActivity().startActivityForResult(intent, OTA_FILE_REQUEST);
}

public void onActivityResult(int requestCode, int resultCode, Intent data) {
  if (requestCode != OTA_FILE_REQUEST) return;
  if (resultCode != Activity.RESULT_OK || data == null || data.getData() == null) {
    otaStatus = "Selection cancelled";
    return;
  }
  if (otaBusy) return;

  final Uri firmwareUri = data.getData();
  final Context appContext = getActivity().getApplicationContext();
  final String deviceIp = curIP;
  otaBusy = true;
  otaPercent = 0;
  otaStatus = "Reading file";
  new Thread(new Runnable() {
    public void run() {
      uploadFirmware(appContext, firmwareUri, deviceIp);
    }
  }, "GyverTwink-OTA").start();
}

int stageFirmware(Context appContext, Uri firmwareUri, File stagedFirmware) throws Exception {
  InputStream input = appContext.getContentResolver().openInputStream(firmwareUri);
  if (input == null) throw new Exception("Cannot open selected file");

  FileOutputStream stagedOutput = null;
  byte[] buffer = new byte[8192];
  long total = 0;
  int firstByte = -1;
  int count;
  try {
    stagedOutput = new FileOutputStream(stagedFirmware);
    while ((count = input.read(buffer)) != -1) {
      if (count > 0) {
        if (firstByte < 0) firstByte = buffer[0] & 0xFF;
        total += count;
        if (total > OTA_MAX_IMAGE_SIZE) throw new Exception("Firmware file is too large");
        stagedOutput.write(buffer, 0, count);
      }
    }
    stagedOutput.flush();
  } finally {
    try {
      input.close();
    } finally {
      if (stagedOutput != null) stagedOutput.close();
    }
  }

  if (total < 24 || firstByte != 0xE9) {
    throw new Exception("Choose the ESP32 app .bin file");
  }
  return (int)total;
}

void uploadFirmware(Context appContext, Uri firmwareUri, String deviceIp) {
  HttpURLConnection connection = null;
  File stagedFirmware = null;
  try {
    stagedFirmware = File.createTempFile("gyvertwink-ota-", ".bin", appContext.getCacheDir());
    int firmwareSize = stageFirmware(appContext, firmwareUri, stagedFirmware);

    otaStatus = "Connecting";
    connection = (HttpURLConnection)new URL("http://" + deviceIp + "/ota").openConnection();
    connection.setRequestMethod("POST");
    connection.setDoOutput(true);
    connection.setUseCaches(false);
    connection.setConnectTimeout(7000);
    connection.setReadTimeout(60000);
    connection.setRequestProperty("Content-Type", "application/octet-stream");
    connection.setRequestProperty("Connection", "close");
    connection.setFixedLengthStreamingMode(firmwareSize);

    InputStream firmwareInput = null;
    OutputStream output = null;
    try {
      firmwareInput = new FileInputStream(stagedFirmware);
      output = connection.getOutputStream();
      byte[] buffer = new byte[8192];
      int sent = 0;
      int count;
      while ((count = firmwareInput.read(buffer)) != -1) {
        if (count == 0) continue;
        sent += count;
        if (sent > firmwareSize) throw new Exception("Firmware file changed during upload");
        output.write(buffer, 0, count);
        otaPercent = sent * 100 / firmwareSize;
        otaStatus = "Uploading " + otaPercent + "%";
      }
      if (sent != firmwareSize) throw new Exception("Firmware file ended before upload completed");
      output.flush();
    } finally {
      try {
        if (firmwareInput != null) firmwareInput.close();
      } finally {
        if (output != null) output.close();
      }
    }

    int response = connection.getResponseCode();
    if (response >= 200 && response < 300) {
      otaPercent = 100;
      otaStatus = "Firmware accepted; checking ESP32 restart";
      connection.disconnect();
      connection = null;
      awaitDeviceRestart(deviceIp);
    } else {
      otaStatus = "Update failed (HTTP " + response + ")";
    }
  } catch (Exception e) {
    otaStatus = "Update failed: " + e.getMessage();
    println("Firmware update failed: " + e);
  } finally {
    if (connection != null) connection.disconnect();
    if (stagedFirmware != null) stagedFirmware.delete();
    otaBusy = false;
  }
}

void awaitDeviceRestart(String deviceIp) {
  try {
    Thread.sleep(2500);
    for (int attempt = 0; attempt < 12; attempt++) {
      HttpURLConnection health = null;
      try {
        health = (HttpURLConnection)new URL("http://" + deviceIp + "/health").openConnection();
        health.setRequestMethod("GET");
        health.setConnectTimeout(1500);
        health.setReadTimeout(1500);
        health.setUseCaches(false);
        if (health.getResponseCode() == HttpURLConnection.HTTP_OK) {
          BufferedReader reader = new BufferedReader(new InputStreamReader(health.getInputStream(), "UTF-8"));
          try {
            otaStatus = "ESP32 online: " + reader.readLine();
          } finally {
            reader.close();
          }
          return;
        }
      } catch (Exception retryable) {
        // The controller may still be rebooting; retry for a short window.
      } finally {
        if (health != null) health.disconnect();
      }
      Thread.sleep(1000);
    }
    otaStatus = "Firmware accepted; ESP32 has not reconnected yet. Search again.";
  } catch (InterruptedException interrupted) {
    Thread.currentThread().interrupt();
    otaStatus = "Firmware accepted; restart check interrupted";
  }
}
