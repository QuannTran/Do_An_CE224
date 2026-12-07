"""SQLite message storage implemented with SQLAlchemy ORM."""

from __future__ import annotations

from datetime import datetime, timezone

from sqlalchemy import DateTime, LargeBinary, String, create_engine, select
from sqlalchemy.engine import Engine
from sqlalchemy.orm import DeclarativeBase, Mapped, mapped_column, sessionmaker


class Base(DeclarativeBase):
    pass


class Message(Base):
    """A TCP or UDP message persisted in SQLite."""

    __tablename__ = "messages"

    id: Mapped[int] = mapped_column(primary_key=True, autoincrement=True)
    protocol: Mapped[str] = mapped_column(String(8), nullable=False)
    direction: Mapped[str] = mapped_column(String(16), nullable=False)
    peer: Mapped[str] = mapped_column(String(255), nullable=False)
    payload: Mapped[bytes] = mapped_column(LargeBinary, nullable=False)
    created_at: Mapped[datetime] = mapped_column(
        DateTime(timezone=True),
        default=lambda: datetime.now(timezone.utc),
        nullable=False,
    )


class SQLiteMessageStore:
    """Create the messages table and provide simple ORM persistence methods."""

    def __init__(self, database_url: str = "sqlite:///messages.db") -> None:
        self._engine: Engine = create_engine(database_url)
        self._sessions = sessionmaker(self._engine, expire_on_commit=False)
        Base.metadata.create_all(self._engine)

    def add_message(
        self,
        protocol: str,
        direction: str,
        peer: str,
        payload: bytes,
    ) -> Message:
        """Insert a message and return its populated ORM object."""
        normalized_protocol = protocol.upper()
        if normalized_protocol not in {"TCP", "UDP"}:
            raise ValueError("protocol must be TCP or UDP")
        if direction not in {"sent", "received"}:
            raise ValueError("direction must be sent or received")

        with self._sessions() as session:
            message = Message(
                protocol=normalized_protocol,
                direction=direction,
                peer=peer,
                payload=payload,
            )
            session.add(message)
            session.commit()
            session.refresh(message)
            return message

    def list_messages(self, limit: int = 100) -> list[Message]:
        """Return the most recently inserted messages, oldest first."""
        if limit <= 0:
            raise ValueError("limit must be greater than zero")
        with self._sessions() as session:
            statement = select(Message).order_by(Message.id.desc()).limit(limit)
            return list(reversed(session.scalars(statement).all()))

    def close(self) -> None:
        """Dispose of the underlying SQLite engine."""
        self._engine.dispose()

    def __enter__(self) -> SQLiteMessageStore:
        return self

    def __exit__(self, *_: object) -> None:
        self.close()
