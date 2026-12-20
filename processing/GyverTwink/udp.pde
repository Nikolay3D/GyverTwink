import java.net.DatagramPacket;
import java.net.DatagramSocket;
import java.net.InetAddress;
import java.net.InetSocketAddress;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

DatagramSocket udpSocket;
ExecutorService udpSendExecutor;

void startUdpTransport() {
  try {
    udpSocket = new DatagramSocket(null);
    udpSocket.setReuseAddress(true);
    udpSocket.setBroadcast(true);
    udpSocket.bind(new InetSocketAddress(port));
    udpSendExecutor = Executors.newSingleThreadExecutor();

    Thread listener = new Thread(new Runnable() {
      public void run() {
        byte[] buffer = new byte[64];
        while (udpSocket != null && !udpSocket.isClosed()) {
          try {
            DatagramPacket packet = new DatagramPacket(buffer, buffer.length);
            udpSocket.receive(packet);
            byte[] data = new byte[packet.getLength()];
            System.arraycopy(packet.getData(), packet.getOffset(), data, 0, packet.getLength());
            receive(data, packet.getAddress().getHostAddress());
          } catch (Exception e) {
            if (udpSocket != null && !udpSocket.isClosed()) println("UDP receive failed: " + e);
          }
        }
      }
    }, "GyverTwink-UDP-RX");
    listener.setDaemon(true);
    listener.start();
  } catch (Exception e) {
    println("UDP socket start failed: " + e);
  }
}

void sendUdpPacket(byte[] data, String address, int destinationPort) {
  if (udpSocket == null || udpSocket.isClosed() || udpSendExecutor == null) return;
  final byte[] payload = data.clone();
  final String target = address;
  final int targetPort = destinationPort;
  udpSendExecutor.execute(new Runnable() {
    public void run() {
      try {
        InetAddress ip = InetAddress.getByName(target);
        DatagramPacket packet = new DatagramPacket(payload, payload.length, ip, targetPort);
        udpSocket.send(packet);
        Thread.sleep(15);
        udpSocket.send(packet);
      } catch (Exception e) {
        println("UDP send failed: " + e);
      }
    }
  });
}
