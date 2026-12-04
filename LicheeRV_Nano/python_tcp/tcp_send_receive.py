"""Small threaded TCP server and synchronous TCP client helpers."""

from __future__ import annotations

import logging
import socket
import threading
from collections.abc import Callable

logger = logging.getLogger(__name__)
Address = tuple[str, int]
DataHandler = Callable[[bytes, Address], bytes | None]


class TCPServer:
    """Accept TCP connections concurrently and pass received chunks to a handler.

    TCP is a byte stream: one call to ``handler`` represents a ``recv`` chunk,
    not necessarily one complete application message. Add framing (for example,
    a newline or length prefix) when messages need explicit boundaries.
    """

    def __init__(
        self,
        host: str,
        port: int,
        handler: DataHandler,
        *,
        backlog: int = 16,
        recv_size: int = 4096,
    ) -> None:
        if recv_size <= 0:
            raise ValueError("recv_size must be greater than zero")
        self._host = host
        self._port = port
        self._handler = handler
        self._backlog = backlog
        self._recv_size = recv_size
        self._stop_event = threading.Event()
        self._lock = threading.Lock()
        self._clients: set[socket.socket] = set()
        self._socket: socket.socket | None = None
        self._thread: threading.Thread | None = None
        self._started = False
        self._closed = False

    @property
    def address(self) -> Address:
        """Return the bound host and port (useful when port is zero)."""
        if self._socket is None:
            raise RuntimeError("The server has not been started")
        host, port = self._socket.getsockname()[:2]
        return str(host), int(port)

    def start(self) -> None:
        """Bind the listening socket and start its accept thread."""
        if self._started or self._closed:
            raise RuntimeError("The server can only be started once")

        server_socket = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        try:
            server_socket.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            server_socket.bind((self._host, self._port))
            server_socket.listen(self._backlog)
            server_socket.settimeout(0.5)
        except OSError:
            server_socket.close()
            raise

        self._socket = server_socket
        self._started = True
        self._thread = threading.Thread(
            target=self._accept_connections,
            name="tcp-accept",
            daemon=True,
        )
        self._thread.start()

    def _accept_connections(self) -> None:
        server_socket = self._socket
        if server_socket is None:
            return

        while not self._stop_event.is_set():
            try:
                client_socket, raw_address = server_socket.accept()
            except socket.timeout:
                continue
            except OSError:
                if not self._stop_event.is_set():
                    logger.exception("TCP accept failed")
                return

            address = (str(raw_address[0]), int(raw_address[1]))
            client_socket.settimeout(0.5)
            with self._lock:
                self._clients.add(client_socket)
            threading.Thread(
                target=self._handle_client,
                args=(client_socket, address),
                name=f"tcp-client-{address[0]}:{address[1]}",
                daemon=True,
            ).start()

    def _handle_client(self, client_socket: socket.socket, address: Address) -> None:
        try:
            with client_socket:
                while not self._stop_event.is_set():
                    try:
                        data = client_socket.recv(self._recv_size)
                    except socket.timeout:
                        continue
                    if not data:
                        break
                    response = self._handler(data, address)
                    if response is not None:
                        client_socket.sendall(response)
        except OSError:
            if not self._stop_event.is_set():
                logger.exception("TCP connection with %s failed", address)
        except Exception:
            logger.exception("TCP handler failed for %s", address)
        finally:
            with self._lock:
                self._clients.discard(client_socket)

    def stop(self) -> None:
        """Stop accepting connections and close active client sockets."""
        self._closed = True
        self._stop_event.set()
        if self._socket is not None:
            self._socket.close()
            self._socket = None

        with self._lock:
            clients = tuple(self._clients)
        for client_socket in clients:
            client_socket.close()

        if self._thread is not None:
            self._thread.join(timeout=1.5)
            self._thread = None

    def __enter__(self) -> TCPServer:
        self.start()
        return self

    def __exit__(self, *_: object) -> None:
        self.stop()


class TCPClient:
    """Synchronous TCP client; received data is returned as raw stream bytes."""

    def __init__(
        self,
        host: str,
        port: int,
        *,
        timeout: float | None = 5.0,
    ) -> None:
        self._socket = socket.create_connection((host, port), timeout=timeout)

    def send(self, data: bytes) -> None:
        """Send all bytes to the connected peer."""
        self._socket.sendall(data)

    def receive(self, max_bytes: int = 4096) -> bytes:
        """Receive up to ``max_bytes`` bytes; an empty result means EOF."""
        if max_bytes <= 0:
            raise ValueError("max_bytes must be greater than zero")
        return self._socket.recv(max_bytes)

    def close(self) -> None:
        self._socket.close()

    def __enter__(self) -> TCPClient:
        return self

    def __exit__(self, *_: object) -> None:
        self.close()
