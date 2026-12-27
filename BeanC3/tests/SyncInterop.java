import bean.sync.BeanReceiver;
import java.io.*;
import java.nio.file.*;
import java.util.*;
import java.util.concurrent.TimeUnit;
import java.util.zip.CRC32;

public final class SyncInterop {
    private static void check(boolean ok) { if (!ok) throw new AssertionError(); }
    private static byte[] packet(byte[] wav,boolean corrupt) throws IOException {
        ByteArrayOutputStream bytes=new ByteArrayOutputStream();
        DataOutputStream out=new DataOutputStream(bytes);
        out.writeBytes("A4S1");
        out.writeInt(Integer.reverseBytes(3));
        out.writeInt(Integer.reverseBytes(wav.length));
        out.writeBytes("1700000000-tf-000001.wav");
        out.writeLong(0);
        out.write(wav);
        CRC32 crc=new CRC32(); crc.update(wav);
        out.writeInt(Integer.reverseBytes((int)crc.getValue()^(corrupt ? 1:0)));
        out.writeBytes("END1"); out.writeInt(Integer.reverseBytes(3));
        return bytes.toByteArray();
    }

    public static void main(String[] args) throws Exception {
        check(Arrays.equals(BeanReceiver.clockCommand(1700000000L),
            new byte[]{-1,85,-86,4,19,101,83,-15,0}));
        check(BeanReceiver.clockCommand(0xffffffffL)[8]==-1);
        for (long bad:new long[]{999999999L,0x100000000L}) {
            try { BeanReceiver.clockCommand(bad); throw new AssertionError(); }
            catch (IllegalArgumentException expected) {}
        }
        check(BeanReceiver.clockAck(new byte[]{-1,85,-86,0,19}));
        check(BeanReceiver.clockAck(new byte[]{-1,85,-86,0,19,-1,85,-86,0,47}));
        check(!BeanReceiver.clockAck(new byte[]{-1,85,-86,0,47}));
        check(!BeanReceiver.clockAck(new byte[]{-1,85,-86,0,19,0}));
        System.out.println("PASS A4 13 Unix time range, byte order and separate/combined replies");
        Path temp=Files.createTempDirectory("bean-receive");
        Process child=new ProcessBuilder(args[0],"sync").redirectError(ProcessBuilder.Redirect.INHERIT).start();
        try {
            check(BeanReceiver.receive(child.getInputStream(),child.getOutputStream(),temp.toFile())==1);
            check(child.waitFor(10,TimeUnit.SECONDS) && child.exitValue()==0);
            File[] saved=temp.toFile().listFiles();
            byte[] expected=Files.readAllBytes(Paths.get("test-ima.wav"));
            check(saved.length==1 && Arrays.equals(expected,Files.readAllBytes(saved[0].toPath())));
            ByteArrayOutputStream ack=new ByteArrayOutputStream();
            byte[] broken=packet(expected,true);
            for (byte[] bad:new byte[][]{broken,Arrays.copyOf(broken,100)}) {
                try {
                    BeanReceiver.receive(new ByteArrayInputStream(bad),ack,temp.toFile());
                    throw new AssertionError();
                } catch (IOException rejected) {
                    check(ack.size()==0 && temp.toFile().list().length==1);
                }
            }
            for (int i=0;i<2;i++)
                check(BeanReceiver.receive(new ByteArrayInputStream(packet(expected,false)),ack,temp.toFile())==3);
            check(temp.toFile().list().length==2 && ack.size()==40);
            expected[100]^=1;
            BeanReceiver.receive(new ByteArrayInputStream(packet(expected,false)),ack,temp.toFile());
            check(temp.toFile().list().length==3);
            System.out.println("PASS Java <-> C: 6s WAV byte match, CRC, truncation, replay, filename collision");
        } finally {
            child.destroyForcibly();
            try (DirectoryStream<Path> files=Files.newDirectoryStream(temp)) {
                for (Path file:files) Files.delete(file);
            }
            Files.delete(temp);
        }
    }
}
