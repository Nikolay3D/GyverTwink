import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.URL;

volatile boolean wifiSetupBusy = false;

void showWifiSetupDialog() {
  if (!found || curIP == null || curIP.length() == 0) {
    otaStatus = "Select the ESP32 first";
    return;
  }

  final Activity activity = getActivity();
  final EditText ssidInput = new EditText(activity);
  ssidInput.setSingleLine(true);
  ssidInput.setHint("Home Wi-Fi name");

  final EditText passwordInput = new EditText(activity);
  passwordInput.setSingleLine(true);
  passwordInput.setHint("Home Wi-Fi password");
  passwordInput.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_PASSWORD);

  LinearLayout fields = new LinearLayout(activity);
  fields.setOrientation(LinearLayout.VERTICAL);
  int padding = (int)(20 * activity.getResources().getDisplayMetrics().density);
  fields.setPadding(padding, padding / 2, padding, 0);
  fields.addView(ssidInput, new LinearLayout.LayoutParams(
    LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT));
  fields.addView(passwordInput, new LinearLayout.LayoutParams(
    LinearLayout.LayoutParams.MATCH_PARENT, LinearLayout.LayoutParams.WRAP_CONTENT));

  new AlertDialog.Builder(activity)
    .setTitle("Connect GyverTwink to home Wi-Fi")
    .setView(fields)
    .setNegativeButton("Cancel", null)
    .setPositiveButton("Connect", new DialogInterface.OnClickListener() {
      public void onClick(DialogInterface dialog, int which) {
        String ssid = ssidInput.getText().toString();
        String password = passwordInput.getText().toString();
        if (ssid.length() == 0) {
          otaStatus = "Wi-Fi name is required";
          return;
        }
        final String deviceIp = curIP;
        new Thread(new Runnable() {
          public void run() {
            sendHomeWifiCredentials(ssid, password, deviceIp);
          }
        }, "GyverTwink-WiFi-Setup").start();
      }
    })
    .show();
}

void sendHomeWifiCredentials(String ssid, String password, String deviceIp) {
  HttpURLConnection connection = null;
  try {
    byte[] ssidBytes = ssid.getBytes("UTF-8");
    byte[] passwordBytes = password.getBytes("UTF-8");
    if (ssidBytes.length > 32 || passwordBytes.length > 63) {
      throw new Exception("Wi-Fi name or password is too long");
    }

    byte[] payload = new byte[2 + ssidBytes.length + passwordBytes.length];
    payload[0] = (byte)ssidBytes.length;
    payload[1] = (byte)passwordBytes.length;
    System.arraycopy(ssidBytes, 0, payload, 2, ssidBytes.length);
    System.arraycopy(passwordBytes, 0, payload, 2 + ssidBytes.length, passwordBytes.length);

    wifiSetupBusy = true;
    otaStatus = "Sending home Wi-Fi settings";
    connection = (HttpURLConnection)new URL("http://" + deviceIp + "/wifi").openConnection();
    connection.setRequestMethod("POST");
    connection.setDoOutput(true);
    connection.setUseCaches(false);
    connection.setConnectTimeout(7000);
    connection.setReadTimeout(15000);
    connection.setRequestProperty("Content-Type", "application/octet-stream");
    connection.setRequestProperty("Connection", "close");
    connection.setFixedLengthStreamingMode(payload.length);

    OutputStream output = connection.getOutputStream();
    try {
      output.write(payload);
      output.flush();
    } finally {
      output.close();
    }

    int response = connection.getResponseCode();
    if (response == 200) {
      otaStatus = "Connected. Join home Wi-Fi and search again";
    } else if (response == 202) {
      otaStatus = "Saved; connection pending. Setup AP stays available";
    } else {
      otaStatus = "Wi-Fi setup failed (HTTP " + response + ")";
    }
  } catch (Exception e) {
    otaStatus = "Wi-Fi setup failed: " + e.getMessage();
    println("Wi-Fi setup failed: " + e);
  } finally {
    if (connection != null) connection.disconnect();
    wifiSetupBusy = false;
  }
}
