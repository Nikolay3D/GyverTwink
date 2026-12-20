import java.io.ByteArrayOutputStream;
import java.io.InputStream;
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
  final String deviceIp = curIP;
  otaBusy = true;
  otaPercent = 0;
  otaStatus = "Reading file";
  new Thread(new Runnable() {
    public void run() {
      uploadFirmware(firmwareUri, deviceIp);
    }
  }, "GyverTwink-OTA").start();
}

void uploadFirmware(Uri firmwareUri, String deviceIp) {
  HttpURLConnection connection = null;
  try {
    InputStream input = getActivity().getContentResolver().openInputStream(firmwareUri);
    if (input == null) throw new Exception("Cannot open selected file");

    ByteArrayOutputStream image = new ByteArrayOutputStream();
    byte[] buffer = new byte[8192];
    int total = 0;
    int count;
    try {
      while ((count = input.read(buffer)) != -1) {
        total += count;
        if (total > OTA_MAX_IMAGE_SIZE) throw new Exception("Firmware file is too large");
        image.write(buffer, 0, count);
      }
    } finally {
      input.close();
    }

    byte[] firmware = image.toByteArray();
    if (firmware.length < 24 || (firmware[0] & 0xFF) != 0xE9) {
      throw new Exception("Choose the ESP32 app .bin file");
    }

    otaStatus = "Connecting";
    connection = (HttpURLConnection)new URL("http://" + deviceIp + "/ota").openConnection();
    connection.setRequestMethod("POST");
    connection.setDoOutput(true);
    connection.setUseCaches(false);
    connection.setConnectTimeout(7000);
    connection.setReadTimeout(60000);
    connection.setRequestProperty("Content-Type", "application/octet-stream");
    connection.setRequestProperty("Connection", "close");
    connection.setFixedLengthStreamingMode(firmware.length);

    OutputStream output = connection.getOutputStream();
    try {
      int offset = 0;
      while (offset < firmware.length) {
        int length = Math.min(buffer.length, firmware.length - offset);
        output.write(firmware, offset, length);
        offset += length;
        otaPercent = offset * 100 / firmware.length;
        otaStatus = "Uploading " + otaPercent + "%";
      }
      output.flush();
    } finally {
      output.close();
    }

    int response = connection.getResponseCode();
    if (response >= 200 && response < 300) {
      otaPercent = 100;
      otaStatus = "Restarting ESP32";
    } else {
      otaStatus = "Update failed (HTTP " + response + ")";
    }
  } catch (Exception e) {
    otaStatus = "Update failed: " + e.getMessage();
    println("Firmware update failed: " + e);
  } finally {
    if (connection != null) connection.disconnect();
    otaBusy = false;
  }
}
