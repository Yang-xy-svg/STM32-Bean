package bean.sync;

import android.net.*;
import android.net.wifi.WifiNetworkSpecifier;
import android.os.Handler;
import android.os.Looper;
import java.io.*;
import java.net.InetSocketAddress;
import java.net.Socket;
import java.nio.charset.StandardCharsets;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

/** Android 10+. One instance per authorized BLE session. Public calls on main thread.
 * The host app owns GATT, permissions, lifecycle and foreground UI. */
public final class BeanWifiSync implements AutoCloseable {
    public interface Host {
        void sendAuthenticated(byte[] request);
        default void clockAcknowledged(boolean confirmed) {}
        void status(int event, int confirmed);
        void failed(String message);
    }

    private final Host host;
    private final ConnectivityManager cm;
    private final File directory;
    private final Handler main=new Handler(Looper.getMainLooper());
    private final ExecutorService worker=Executors.newSingleThreadExecutor();
    private ConnectivityManager.NetworkCallback callback;
    private Network network;
    private NetworkRequest request;
    private volatile Socket socket;
    private volatile int generation;
    private int port;
    private int pendingMode;
    private boolean active, waiting;
    private volatile boolean batchReceived;
    private final Runnable timeout=()->fail("No sync response");
    private final Runnable clockTimeout=()->sendSync(false);

    public BeanWifiSync(ConnectivityManager manager,File privateDirectory,Host host) {
        this.cm=manager;
        this.directory=privateDirectory;
        this.host=host;
    }

    public void start(boolean whenDocked) {
        if (active || worker.isShutdown()) throw new IllegalStateException();
        byte[] clock=BeanReceiver.clockCommand(System.currentTimeMillis()/1000L);
        active=true;
        batchReceived=false;
        pendingMode=whenDocked ? 1:2;
        main.postDelayed(clockTimeout,2000);
        host.sendAuthenticated(clock);
    }

    // Existing E0-only notification routers may omit the time ACK.
    // Keep upload usable but never claim the clock was confirmed on timeout.
    private void sendSync(boolean clockOk) {
        if (!active || pendingMode==0) return;
        main.removeCallbacks(clockTimeout);
        int mode=pendingMode;
        pendingMode=0;
        main.postDelayed(timeout,10000);
        host.sendAuthenticated(BeanReceiver.command(mode));
        host.clockAcknowledged(clockOk);
    }

    /** Forward reassembled 13 and E0 frames from FFF1, including FF 55 AA LL OP. */
    public void onEvent(byte[] frame) {
        if (pendingMode!=0) {
            if (BeanReceiver.clockAck(frame)) sendSync(true);
            return;
        }
        if (!active || frame.length<6 || frame[0]!=-1 || frame[1]!=85 || frame[2]!=-86 ||
            frame[4]!=(byte)224 || frame.length!=5+(frame[3]&255)) return;
        int event=frame[5]&255;
        if (frame.length!=(event==2 ? 32:10)) { fail("Malformed event"); return; }
        main.removeCallbacks(timeout);
        if (event==2) {
            port=(frame[6]&255)|((frame[7]&255)<<8);
            String key=new String(frame,8,24,StandardCharsets.US_ASCII);
            if (port==0 || !key.matches("[0-9a-f]{24}")) { fail("Invalid AP details"); return; }
            WifiNetworkSpecifier spec=new WifiNetworkSpecifier.Builder()
                .setSsid("HFTC_AP").setWpa2Passphrase(key).build();
            request=new NetworkRequest.Builder().addTransportType(NetworkCapabilities.TRANSPORT_WIFI)
                .removeCapability(NetworkCapabilities.NET_CAPABILITY_INTERNET)
                .setNetworkSpecifier(spec).build();
            waiting=true;
            requestWifi();
            host.status(event,0);
            return;
        }
        int count=(frame[6]&255)|((frame[7]&255)<<8)|((frame[8]&255)<<16)|(frame[9]<<24);
        if (event==3 && request!=null) {
            batchReceived=false;
            disconnectSocket();
            waiting=true;
            if (network!=null) connect();
            else requestWifi();
        } else if (event!=1) release();
        host.status(event,count);
    }

    private void requestWifi() {
        if (callback!=null) return;
        callback=new ConnectivityManager.NetworkCallback() {
            public void onAvailable(Network n) {
                if (callback!=this) return;
                network=n;
                if (waiting) connect();
            }
            public void onLost(Network n) {
                if (callback!=this || !n.equals(network)) return;
                network=null;
                disconnectSocket();
                waiting=true;
                unregister();
                if (active && !batchReceived) requestWifi();
            }
            public void onUnavailable() {
                if (callback==this) { callback=null; fail("Wi-Fi unavailable"); }
            }
        };
        try { cm.requestNetwork(request,callback,main,40000); }
        catch (RuntimeException ex) { callback=null; fail("Check Wi-Fi permissions"); }
    }

    private void connect() {
        waiting=false;
        final int id=++generation;
        Network route=network;
        int tcpPort=port;
        worker.execute(()->{
            for (int attempt=0;attempt<4 && id==generation;attempt++) {
                boolean opened=false;
                try (Socket s=route.getSocketFactory().createSocket()) {
                    socket=s;
                    if (id!=generation) return;
                    s.connect(new InetSocketAddress("192.168.4.1",tcpPort),2000);
                    opened=true;
                    s.setSoTimeout(15000);
                    BeanReceiver.receive(s.getInputStream(),s.getOutputStream(),directory);
                    if (id==generation) {
                        batchReceived=true;
                        main.post(()->{ if (id==generation) main.postDelayed(timeout,15000); });
                    }
                    return; // Only the device's BLE event 04 confirms the whole batch.
                } catch (IOException ex) {
                    if (opened || id!=generation) return; // Wait for E0 retry or terminal event.
                    try { Thread.sleep(500); }
                    catch (InterruptedException interrupted) { Thread.currentThread().interrupt(); return; }
                }
            }
            main.post(()->{ if (id==generation) fail("Cannot connect to recording device"); });
        });
    }

    private void disconnectSocket() {
        ++generation;
        Socket s=socket;
        if (s!=null) try { s.close(); } catch (IOException ignored) {}
    }

    private void unregister() {
        if (callback!=null) {
            try { cm.unregisterNetworkCallback(callback); } catch (IllegalArgumentException ignored) {}
            callback=null;
        }
    }

    private void release() {
        active=waiting=false;
        pendingMode=0;
        main.removeCallbacks(clockTimeout);
        main.removeCallbacks(timeout);
        disconnectSocket();
        unregister();
        request=null;
        network=null;
    }

    public void cancel() {
        boolean notify=active && pendingMode==0;
        release();
        if (notify) host.sendAuthenticated(BeanReceiver.command(0));
    }

    private void fail(String message) { cancel(); host.failed(message); }
    public void onBleDisconnected() { release(); }
    public void close() { release(); worker.shutdownNow(); }
}
