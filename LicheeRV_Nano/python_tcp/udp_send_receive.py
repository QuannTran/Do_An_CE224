"""UDP client and a server that processes datagrams with a thread pool."""

from __future__ import annotations

import logging
import socket
import threading
from collections.abc import Callable
from concurrent.futures import ThreadPoolExecutor

logger = logging.getLogger(__name__)
Address = tuple[str, int]
DatagramHandler = Callable[[bytes, Address], bytes | None]


class UDPServer:
    """Receive UDP datagrams on one thread and process them concurrently."""

    def __init__(
        self,
        host: str,
        port: int,
        handler: DatagramHandler,
        *,
        max_workers: int = 4,
        recv_size: int = 65507,
    ) -> None:
        if max_workers <= 0:
            raise ValueError("max_workers must be greater than zero")
        if recv_size <= 0:
            raise ValueError("recv_size must be greater than zero")
        self._host = host
        self._port = port
        self._handler = handler
        self._recv_size = recv_size
        self._executor = ThreadPoolExecutor(
            max_workers=max_workers,
            thread_name_prefix="udp-worker",
        )
        self._stop_event = threading.Event()
        self._socket: socket.socket | None = None
        self._thread: threading.Thread | None = None
        self._started = False
        self._closed = False

    @property
    def address(self) -> Address:
        if self._socket is None:
            raise RuntimeError("The server has not been started")
        host, port = self._socket.getsockname()[:2]
        return str(host), int(port)

    def start(self) -> None:
        """Bind the UDP socket and start its receive thread."""
        if self._started or self._closed:
            raise RuntimeError("The server can only be started once")

        server_socket = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        try:
            server_socket.bind((self._host, self._port))
            server_socket.settimeout(0.5)
        except OSError:
            server_socket.close()
            raise

        self._socket = server_socket
        self._started = True
        self._thread = threading.Thread(
            target=self._receive_datagrams,
            name="udp-receive",
            daemon=True,
        )
        self._thread.start()

    def _receive_datagrams(self) -> None:
        server_socket = self._socket
        if server_socket is None:
            return

        while not self._stop_event.is_set():
            try:
                data, raw_address = server_socket.recvfrom(self._recv_size)
            except socket.timeout:
                continue
            except OSError:
                if not self._stop_event.is_set():
                    logger.exception("UDP receive failed")
                return

            address = (str(raw_address[0]), int(raw_address[1]))
            try:
                self._executor.submit(
                    self._handle_datagram,
                    server_socket,
                    data,
                    address,
                )
            except RuntimeError:
                if not self._stop_event.is_set():
                    logger.exception("Could not schedule UDP datagram handler")
                return

    def _handle_datagram(
        self,
        server_socket: socket.socket,
        data: bytes,
        address: Address,
    ) -> None:
        try:
            response = self._handler(data, address)
            if response is not None:
                server_socket.sendto(response, address)
        except OSError:
            if not self._stop_event.is_set():
                logger.exception("UDP response to %s failed", address)
        except Exception:
            logger.exception("UDP handler failed for %s", address)

    def stop(self) -> None:
        """Stop receiving and wait for queued datagrams to finish processing."""
        self._closed = True
        if self._socket is None and self._thread is None:
            self._executor.shutdown(wait=True)
            return

        self._stop_event.set()
        if self._socket is not None:
            self._socket.close()
            self._socket = None
        if self._thread is not None:
            self._thread.join(timeout=1.5)
            self._thread = None
        self._executor.shutdown(wait=True)

    def __enter__(self) -> UDPServer:
        self.start()
        return self

    def __exit__(self, *_: object) -> None:
        self.stop()


class UDPClient:
    """Synchronous UDP client with explicit send and receive operations."""

    def __init__(self, *, timeout: float | None = 5.0) -> None:
        self._socket = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self._socket.settimeout(timeout)

    def send_to(self, data: bytes, host: str, port: int) -> None:
        """Send one datagram to ``host:port``."""
        self._socket.sendto(data, (host, port))

    def receive_from(self, max_bytes: int = 65507) -> tuple[bytes, Address]:
        """Receive one datagram and return its payload and sender address."""
        if max_bytes <= 0:
            raise ValueError("max_bytes must be greater than zero")
        data, raw_address = self._socket.recvfrom(max_bytes)
        return data, (str(raw_address[0]), int(raw_address[1]))

    def close(self) -> None:
        self._socket.close()

    def __enter__(self) -> UDPClient:
        return self

    def __exit__(self, *_: object) -> None:
        self.close()
