"""Run local TCP, UDP, and SQLite ORM examples."""

from __future__ import annotations

from sqlite_orm import SQLiteMessageStore
from tcp_send_receive import TCPClient, TCPServer
from udp_send_receive import UDPClient, UDPServer


def main() -> None:
    tcp_payload = b"Hello from TCP\n"
    tcp_server = TCPServer(
        "127.0.0.1",
        0,
        lambda data, _address: b"TCP echo: " + data,
    )
    tcp_server.start()
    try:
        with TCPClient(*tcp_server.address) as client:
            client.send(tcp_payload)
            tcp_response = client.receive()
        print("TCP:", tcp_response.decode("utf-8").rstrip())
    finally:
        tcp_server.stop()

    udp_payload = b"Hello from UDP"
    udp_server = UDPServer(
        "127.0.0.1",
        0,
        lambda data, _address: b"UDP echo: " + data,
    )
    udp_server.start()
    try:
        with UDPClient() as client:
            client.send_to(udp_payload, *udp_server.address)
            udp_response, peer = client.receive_from()
        print(f"UDP from {peer}: {udp_response.decode('utf-8')}")
    finally:
        udp_server.stop()

    with SQLiteMessageStore("sqlite:///example_messages.db") as store:
        store.add_message("TCP", "sent", "127.0.0.1", tcp_payload)
        store.add_message("UDP", "received", "127.0.0.1", udp_response)
        for message in store.list_messages():
            print(
                f"DB #{message.id} {message.protocol} {message.direction} "
                f"from {message.peer}: {message.payload!r}"
            )


if __name__ == "__main__":
    main()
