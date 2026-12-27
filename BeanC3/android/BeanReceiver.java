package bean.sync;

import java.io.*;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.Arrays;
import java.util.zip.CRC32;

/** Blocking A4S1 receiver. Give it a private directory and one worker per session. */
public final class BeanReceiver {
    private BeanReceiver() {}

    // A4 13 uses unsigned Unix seconds, big endian on FFF3.
    public static byte[] clockCommand(long epochSeconds) {
        if (epochSeconds<1000000000L || epochSeconds>0xffffffffL)
            throw new IllegalArgumentException("Check phone time");
        return new byte[]{(byte)255,85,(byte)170,4,0x13,(byte)(epochSeconds>>>24),
            (byte)(epochSeconds>>>16),(byte)(epochSeconds>>>8),(byte)epochSeconds};
    }

    public static boolean clockAck(byte[] frame) {
        // Hosts may split 13 and 2F or pass one complete notification.
        return (frame.length==5 || (frame.length==10 && frame[5]==-1 && frame[6]==85 &&
            frame[7]==-86 && frame[8]==0 && frame[9]==0x2f)) &&
            frame[0]==-1 && frame[1]==85 && frame[2]==-86 && frame[3]==0 && frame[4]==0x13;
    }

    public static byte[] command(int mode) {
        if (mode<0 || mode>2) throw new IllegalArgumentException();
        return new byte[]{(byte)255,85,(byte)170,1,(byte)224,(byte)mode};
    }

    private static boolean identical(File a, File b) throws IOException {
        if (a.length()!=b.length()) return false;
        try (DataInputStream left=new DataInputStream(new FileInputStream(a));
             DataInputStream right=new DataInputStream(new FileInputStream(b))) {
            byte[] x=new byte[8192], y=new byte[8192];
            for (long leftBytes=a.length();leftBytes>0;leftBytes-=x.length) {
                int n=(int)Math.min(x.length,leftBytes);
                left.readFully(x,0,n);
                right.readFully(y,0,n);
                if (!Arrays.equals(x,y)) return false;
            }
        }
        return true;
    }

    private static int save(DataInputStream in,File dir) throws IOException {
        int size=Integer.reverseBytes(in.readInt());
        if (size<316 || size>32*1024*1024 || (size-60)%256!=0)
            throw new IOException("Unexpected WAV size");
        byte[] field=new byte[32];
        in.readFully(field);
        int end=0;
        while (end<field.length && field[end]!=0) end++;
        String name=new String(field,0,end,StandardCharsets.US_ASCII);
        if (!name.matches("[0-9]{10}-tf-[0-9]{6,10}\\.wav"))
            throw new IOException("Invalid recording name");
        CRC32 crc=new CRC32();
        File temp=File.createTempFile("bean-", ".part",dir);
        try {
            try (FileOutputStream file=new FileOutputStream(temp)) {
                byte[] buffer=new byte[8192];
                while (size>0) {
                    int n=Math.min(size,buffer.length);
                    in.readFully(buffer,0,n);
                    file.write(buffer,0,n);
                    crc.update(buffer,0,n);
                    size-=n;
                }
                if ((int)crc.getValue()!=Integer.reverseBytes(in.readInt()))
                    throw new IOException("CRC mismatch");
                file.getFD().sync();
            }
            File target=new File(dir,name);
            for (int i=1;target.exists();i++) {
                if (identical(temp,target)) return (int)crc.getValue();
                target=new File(dir,name.substring(0,name.length()-4)+"-"+i+".wav");
            }
            Files.move(temp.toPath(),target.toPath());
            return (int)crc.getValue();
        } finally {
            Files.deleteIfExists(temp.toPath());
        }
    }

    /** Returns the device's cumulative count. Reconnects can start above 1. */
    public static int receive(InputStream source,OutputStream sink,File directory) throws IOException {
        DataInputStream in=new DataInputStream(new BufferedInputStream(source));
        DataOutputStream out=new DataOutputStream(sink);
        int last=0;
        for (;;) {
            int tag=in.readInt();
            int seq=Integer.reverseBytes(in.readInt());
            if (tag==0x454e4431 && last>0 && seq==last) {
                out.writeInt(tag);
                out.writeInt(Integer.reverseBytes(last));
                out.flush();
                return last;
            }
            if (tag!=0x41345331 || seq<1 || (last!=0 && seq!=last+1))
                throw new IOException("Out of order A4S1 header");
            int crc=save(in,directory);
            out.writeInt(0x41434b31);
            out.writeInt(Integer.reverseBytes(seq));
            out.writeInt(Integer.reverseBytes(crc));
            out.flush();
            last=seq;
        }
    }
}
