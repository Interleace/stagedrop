import java.io.ByteArrayInputStream;
import java.io.EOFException;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.ServerSocket;
import java.net.Socket;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.nio.file.Paths;
import java.util.Arrays;

public final class StageDrop {
    private static final int DEFAULT_PORT = 5005;
    private static final int BUFFER_SIZE = 65536;
    private static final int MAX_NAME_LENGTH = 256;
    private static final byte[] MAGIC = {'S', 'D', 'R', 'P'};

    private StageDrop() {}

    private static int sendAll(OutputStream out, byte[] buffer) {
        try {
            out.write(buffer);
            return 0;
        } catch (IOException e) {
            return -1;
        }
    }

    private static int recvAll(InputStream in, byte[] buffer) {
        int position = 0;

        try {
            while (position < buffer.length) {
                int received = in.read(buffer, position, buffer.length - position);
                if (received < 0) {
                    return -1;
                }
                position += received;
            }
            return 0;
        } catch (IOException e) {
            return -1;
        }
    }

    private static Socket socket(String host, int port) throws IOException {
        return new Socket(host, port);
    }

    private static ServerSocket serverSocket(int port) throws IOException {
        return new ServerSocket(port);
    }

    private static byte[] header(int nameLength, long fileSize) {
        byte[] header = new byte[14];
        System.arraycopy(MAGIC, 0, header, 0, MAGIC.length);
        header[4] = (byte) (nameLength >>> 8);
        header[5] = (byte) nameLength;

        for (int i = 0; i < 8; i++) {
            header[6 + i] = (byte) (fileSize >>> ((7 - i) * 8));
        }
        return header;
    }

    private static long fileSize(byte[] header) {
        long size = 0;
        for (int i = 0; i < 8; i++) {
            size = (size << 8) | (header[6 + i] & 0xffL);
        }
        return size;
    }

    private static String cleanFilename(String name) {
        Path path = Paths.get(name.replace('\\', '/'));
        Path filename = path.getFileName();
        return filename == null ? "-" : filename.toString();
    }

    private static int runTx(String host, int port, String source) throws IOException {
        InputStream input;
        long size;
        String name;

        if (source.equals("-")) {
            byte[] data = System.in.readAllBytes();
            input = new ByteArrayInputStream(data);
            size = data.length;
            name = "-";
        } else {
            Path path = Path.of(source);
            input = Files.newInputStream(path);
            size = Files.size(path);
            name = cleanFilename(source);
        }

        byte[] nameBytes = name.getBytes(StandardCharsets.UTF_8);
        if (nameBytes.length > MAX_NAME_LENGTH) {
            nameBytes = Arrays.copyOf(nameBytes, MAX_NAME_LENGTH);
        }

        try (input; Socket socket = socket(host, port)) {
            OutputStream out = socket.getOutputStream();

            if (sendAll(out, header(nameBytes.length, size)) < 0) {
                throw new IOException("Header konnte nicht gesendet werden");
            }
            if (sendAll(out, nameBytes) < 0) {
                throw new IOException("Name konnte nicht gesendet werden");
            }

            System.err.printf("tx: Sende '%s' (%d Bytes) -> %s:%d%n", name, size, host, port);

            byte[] buffer = new byte[BUFFER_SIZE];
            long remaining = size;

            while (remaining > 0) {
                int wanted = (int) Math.min(buffer.length, remaining);
                int read = input.read(buffer, 0, wanted);
                if (read < 0) {
                    throw new EOFException("Quelldatei endete zu früh");
                }

                byte[] chunk = read == buffer.length
                    ? buffer
                    : Arrays.copyOf(buffer, read);

                if (sendAll(out, chunk) < 0) {
                    throw new IOException("Nutzdaten konnten nicht gesendet werden");
                }
                remaining -= read;
            }
        }

        return 0;
    }

    private static void receive(Socket client) throws IOException {
        InputStream in = client.getInputStream();
        byte[] header = new byte[14];

        if (recvAll(in, header) < 0) {
            throw new EOFException("Unvollständiger Header");
        }
        if (!Arrays.equals(Arrays.copyOf(header, 4), MAGIC)) {
            throw new IOException("Unbekanntes Protokoll");
        }

        int nameLength = ((header[4] & 0xff) << 8) | (header[5] & 0xff);
        if (nameLength > MAX_NAME_LENGTH) {
            throw new IOException("Dateiname ist zu lang");
        }

        long size = fileSize(header);
        if (size < 0) {
            throw new IOException("Datei ist zu groß oder wat");
        }

        byte[] nameBytes = new byte[nameLength];
        if (recvAll(in, nameBytes) < 0) {
            throw new EOFException("Unvollständiger Dateiname");
        }

        String name = cleanFilename(new String(nameBytes, StandardCharsets.UTF_8));
        boolean isFile = !name.isEmpty() && !name.equals("-");
        OutputStream out = isFile ? Files.newOutputStream(Path.of(name)) : System.out;

        System.err.printf("rx: Empfange '%s' (%d Bytes)%n", name, size);

        try {
            byte[] buffer = new byte[BUFFER_SIZE];
            long remaining = size;

            while (remaining > 0) {
                int wanted = (int) Math.min(buffer.length, remaining);
                int read = in.read(buffer, 0, wanted);
                if (read < 0) {
                    throw new EOFException("Übertragung endete zu früh");
                }
                out.write(buffer, 0, read);
                remaining -= read;
            }
            out.flush();
        } finally {
            if (isFile) {
                out.close();
            }
        }

        if (isFile) {
            System.err.printf("rx: Gespeichert unter '%s'%n", name);
        }
    }

    private static int runRx(int port) throws IOException {
        try (ServerSocket server = serverSocket(port)) {
            System.err.printf("rx: Lauscht auf TCP/%d%n", port);

            while (true) {
                try (Socket client = server.accept()) {
                    receive(client);
                } catch (IOException e) {
                    System.err.println("rx: " + e.getMessage());
                }
            }
        }
    }

    static int launch(String[] args) {
        try {
            if (args.length >= 2 && args[0].equals("tx")) {
                String host = args[1];
                int port = args.length >= 3 ? Integer.parseInt(args[2]) : DEFAULT_PORT;
                String source = args.length >= 4 ? args[3] : "-";
                return runTx(host, port, source);
            }

            if (args.length >= 1 && args[0].equals("rx")) {
                int port = args.length >= 2 ? Integer.parseInt(args[1]) : DEFAULT_PORT;
                return runRx(port);
            }

            System.err.println("Nutzung:");
            System.err.println("  java StageDrop rx [port]");
            System.err.println("  java StageDrop tx <ziel-ip> [port] <datei>");
            System.err.println("  java StageDrop tx <ziel-ip> [port] -");
            return 1;
        } catch (NumberFormatException e) {
            System.err.println("Ungültiger Port");
            return 1;
        } catch (IOException e) {
            System.err.println("stagedrop: " + e.getMessage());
            return 1;
        }
    }

    public static void main(String[] args) {
        System.exit(launch(args));
    }
}
