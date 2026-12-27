import com.example.audio_app.ble.BleFilePacket;
import com.example.audio_app.ble.BleFileProtocol;
import com.example.audio_app.data.OpenMicProtocol;
import java.io.*;
import java.nio.charset.StandardCharsets;
import java.util.Arrays;

class AppInterop {
    static final BleFileProtocol protocol = BleFileProtocol.INSTANCE;
    static int seq = 65530;
    static DataInputStream input;
    static OutputStream output;

    static BleFilePacket request(int op, int offset, String name) throws Exception {
        seq = (seq + 1) & 65535;
        byte[] bytes = protocol.request(op, seq, offset, name);
        output.write(bytes.length);
        output.write(bytes);
        output.flush();
        return protocol.parse(input.readNBytes(input.readUnsignedShort()), seq);
    }

    public static void main(String[] args) throws Exception {
        Process p = new ProcessBuilder(args[0], "serve").redirectError(ProcessBuilder.Redirect.INHERIT).start();
        try {
            input = new DataInputStream(p.getInputStream());
            output = p.getOutputStream();
            BleFilePacket item = request(1,0,"");
            String name = new String(item.getData(), StandardCharsets.US_ASCII);
            if (!OpenMicProtocol.INSTANCE.isValidFileName(name) || item.getTotal()!=48956)
                throw new AssertionError("listing");
            ByteArrayOutputStream wav = new ByteArrayOutputStream();
            while (wav.size()<item.getTotal()) {
                BleFilePacket packet = request(2,wav.size(),name);
                if (packet.getOffset()!=wav.size() || packet.getTotal()!=item.getTotal() ||
                        packet.getData().length==0) throw new AssertionError("offset or size");
                // Simulate disconnect after persisting part of a chunk.
                int count = wav.size()==480 ? 137 : packet.getData().length;
                wav.write(packet.getData(),0,count);
            }
            byte[] data = wav.toByteArray();
            OpenMicProtocol.INSTANCE.validateCompleteWav(Arrays.copyOf(data,44),data.length);
            if (data[20]!=17 || data[34]!=4 || data[40]!='f' || data[52]!='d')
                throw new AssertionError("IMA ADPCM WAV");
            if (request(1,0,name).getStatus()!=1) throw new AssertionError("end");
            output.close();
            if (p.waitFor()!=0) throw new AssertionError("firmware test");
            System.out.println("PASS: AudioAPP parser, CRC, sequence wrap, resume at byte 617, WAV " + data.length);
        } finally {
            p.destroy();
        }
    }
}
