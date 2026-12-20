void receive(byte[] ubuf, String sourceIp) {
  if (ubuf == null || ubuf.length < 3) return;
  if (ubuf[0] != 'G' || ubuf[1] != 'T') return;
  int[] data = new int[10];
  for (int i = 0; i < min(ubuf.length - 2, data.length); i++) {
    data[i] = int(ubuf[i+2]);
    //println(data[i]);
  }

  if (parseMode != data[0]) return;

  switch (data[0]) {
  case 0: // Поиск
    String deviceId;
    if (ubuf.length >= 10) {
      String mac = "";
      for (int i = 4; i < 10; i++) {
        String octet = Integer.toHexString(ubuf[i] & 0xFF).toUpperCase();
        if (octet.length() < 2) octet = "0" + octet;
        if (i > 4) mac += ":";
        mac += octet;
      }
      deviceId = "GyverTwink " + mac;
    } else {
      deviceId = "GyverTwink " + (sourceIp == null ? "" : sourceIp);
    }
    if (sourceIp == null || sourceIp.length() == 0) {
      sourceIp = brIP.substring(0, brIP.lastIndexOf('.')+1) + str(data[1]);
    }
    if (!ips.hasValue(deviceId)) ips.append(deviceId);
    deviceIps.put(deviceId, sourceIp);
    break;

  case 1: // Настройки 
    searchF = false;
    leds.text = str(data[1] * 100 + data[2]);
    power.value = boolean(data[3]);
    bri.value = data[4];
    auto.value = boolean(data[5]);
    rnd.value = boolean(data[6]);
    prd.value = data[7];
    offT.value = boolean(data[8]);
    offS.value = data[9];
    break;

  case 4: // Эффект
    fav.value = boolean(data[1]);
    scl.value = data[2];
    spd.value = data[3];
    break;
  }
}
