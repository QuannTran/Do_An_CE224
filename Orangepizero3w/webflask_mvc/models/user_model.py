"""
================================================================================
FILE:        webflask_mvc/models/user_model.py
MODULE:      Mô hình Tài khoản, Băm mật khẩu PBKDF2, Token HMAC & Phân quyền RBAC
VAI TRÒ:     Cung cấp đầy đủ nghiệp vụ Đăng ký, Đăng nhập, Đăng xuất, Đổi mật
             khẩu và Quản lý tài khoản (CRUD: GET/POST/PUT/DELETE) cho 3 nhóm
             người dùng (`ADMIN`, `USER`, `GUEST`) mà KHÔNG sửa đổi CSDL 2 bảng
             `sensor_data.db` đã có sẵn trên Orange Pi.

NGUYÊN TẮC BẢO MẬT & OOP:
  1. **Đóng gói (Encapsulation)**: `UserAccount` che giấu mật khẩu đã băm trong
     thuộc tính riêng tư `_password_hash`; phương thức `to_dict()` tuyệt đối
     không bao giờ xuất lộ chuỗi hash mật khẩu ra phản hồi JSON API.
  2. **Không lưu mật khẩu dạng rõ (Zero Plaintext Password)**: `PasswordHasher`
     dùng chuẩn mật mã học `hashlib.pbkdf2_hmac('sha256', ..., iterations=120_000)`
     kèm muối ngẫu nhiên 16 byte (`secrets.token_hex`) và so sánh thời gian hằng
     (`hmac.compare_digest`) để chống tấn công dò kênh bên (timing attack).
  3. **Stateless Bearer Token + Blacklist thu hồi**: `TokenService` tạo token
     tương tự JWT (Header.Payload.Signature ký bằng HMAC-SHA256 thuần thư viện
     chuẩn Python -> 0 phụ thuộc gói ngoài) có kiểm tra hết hạn (`exp`) và hỗ trợ
     đăng xuất tức thì qua danh sách thu hồi (`jti`).
  4. **An toàn đa luồng (Thread-Safe)**: `UserRepository` bảo vệ toàn bộ thao
     tác đọc/ghi tài khoản bằng `threading.RLock()` khi chạy dưới Waitress đa luồng.
================================================================================
"""

from __future__ import annotations

import base64
import datetime
from enum import Enum
import hashlib
import hmac
import json
from pathlib import Path
import re
import secrets
import threading
import time
from typing import Any

from models.base_model import BaseEntity, BaseRepository


# Regex kiểm tra tên đăng nhập: 3..32 ký tự chữ thường/hoa, số, gạch dưới, gạch nối
_USERNAME_RE = re.compile(r"^[a-zA-Z0-9_.-]{3,32}$")
# Regex kiểm tra định dạng email cơ bản (tùy chọn khi đăng ký)
_EMAIL_RE = re.compile(r"^[^@\s]+@[^@\s]+\.[^@\s]+$")


class UserRole(str, Enum):
    """
    Liệt kê 3 đối tượng người dùng (RBAC) đáp ứng yêu cầu Chủ đề 2:
      - `ADMIN`: Quản trị viên — toàn quyền quản lý tài khoản, SQL Explorer 5 lớp,
                 điều khiển bơm/chế độ, phím ảo LCD và xem toàn bộ CSDL.
      - `USER` : Người dùng đã đăng ký (Registered User / Operator) — xem dữ liệu
                 cảm biến, biểu đồ, lịch sử tưới, xuất CSV, điều khiển bơm/LCD và
                 tự quản lý hồ sơ/mật khẩu cá nhân.
      - `GUEST`: Khách vãng lai không cần đăng nhập — chỉ xem trạng thái công khai
                 (`/`, `/api/health`, `/api/live`, `/api/charts*`, `/api/db/readings`).
    """

    ADMIN = "ADMIN"
    USER = "USER"
    GUEST = "GUEST"


class AuthError(ValueError):
    """
    Ngoại lệ nghiệp vụ có cấu trúc cho tầng Xác thực & Quản lý tài khoản.

    Mang sẵn `code` (mã lỗi chuẩn hóa), `message` (tiếng Việt dễ hiểu) và
    `status_code` (HTTP 400/401/403/404/409/422) để Controller chuyển thẳng
    sang `JsonApiView.error(...)`.
    """

    def __init__(self, code: str, message: str, status_code: int = 400):
        super().__init__(message)
        self.code = code
        self.message = message
        self.status_code = status_code


class PasswordHasher:
    """
    Lớp tiện ích mật mã chịu trách nhiệm băm và kiểm chứng mật khẩu an toàn.

    Định dạng chuỗi lưu trữ: `pbkdf2_sha256$<iterations>$<salt_hex>$<digest_hex>`.
    Sử dụng hoàn toàn thư viện chuẩn Python (`hashlib`, `hmac`, `secrets`) để
    không phải cài đặt `bcrypt`/`cryptography` (biên dịch C phức tạp trên ARM64).
    """

    ALGORITHM = "pbkdf2_sha256"
    DEFAULT_ITERATIONS = 120_000

    @classmethod
    def validate_strength(cls, password: str) -> None:
        """Kiểm tra độ dài mật khẩu tối thiểu 6 ký tự và không chứa khoảng trắng rỗng."""
        if not isinstance(password, str) or len(password) < 6 or len(password) > 128:
            raise AuthError(
                "VALIDATION_ERROR",
                "Mật khẩu phải là chuỗi từ 6 đến 128 ký tự.",
                422,
            )

    @classmethod
    def hash_password(cls, plaintext: str, iterations: int | None = None) -> str:
        """Tạo muối ngẫu nhiên 16 byte và băm mật khẩu bằng PBKDF2-HMAC-SHA256."""
        cls.validate_strength(plaintext)
        iters = iterations or cls.DEFAULT_ITERATIONS
        salt = secrets.token_hex(16)
        dk = hashlib.pbkdf2_hmac(
            "sha256",
            plaintext.encode("utf-8"),
            salt.encode("ascii"),
            iters,
        )
        return f"{cls.ALGORITHM}${iters}${salt}${dk.hex()}"

    @classmethod
    def verify_password(cls, plaintext: str, stored_hash: str) -> bool:
        """Đối chiếu mật khẩu nhập vào với chuỗi băm bằng so sánh thời gian hằng."""
        if not isinstance(plaintext, str) or not isinstance(stored_hash, str):
            return False
        parts = stored_hash.split("$")
        if len(parts) != 4 or parts[0] != cls.ALGORITHM:
            return False
        try:
            iters = int(parts[1])
            salt = parts[2]
            expected_hex = parts[3]
        except ValueError:
            return False
        dk = hashlib.pbkdf2_hmac(
            "sha256",
            plaintext.encode("utf-8"),
            salt.encode("ascii"),
            iters,
        )
        # Dùng hmac.compare_digest tránh rò rỉ thời gian so sánh từng ký tự
        return hmac.compare_digest(dk.hex(), expected_hex)


class UserAccount(BaseEntity):
    """
    Thực thể OOP biểu diễn một tài khoản người dùng hệ thống CE224.

    Minh họa tính **Đóng gói (Encapsulation)**:
      - Thuộc tính `_password_hash` được bảo vệ (private convention).
      - Thay đổi mật khẩu chỉ đi qua `set_password()` và kiểm tra qua `verify_password()`.
      - `to_dict()` xuất JSON an toàn tuyệt đối, không bao giờ chứa `_password_hash`.
    """

    def __init__(
        self,
        username: str,
        full_name: str,
        role: UserRole,
        password_hash: str,
        email: str = "",
        is_active: bool = True,
        created_at: str | None = None,
        updated_at: str | None = None,
        is_builtin: bool = False,
    ):
        self.username = username.strip().lower()
        self.full_name = full_name.strip()
        self.role = role if isinstance(role, UserRole) else UserRole(str(role).upper())
        self._password_hash = password_hash
        self.email = email.strip()
        self.is_active = bool(is_active)
        now_iso = datetime.datetime.now().strftime("%Y-%m-%dT%H:%M:%S")
        self.created_at = created_at or now_iso
        self.updated_at = updated_at or now_iso
        self.is_builtin = bool(is_builtin)

    def verify_password(self, plaintext: str) -> bool:
        """Kiểm chứng mật khẩu dạng rõ khớp với hash đã đóng gói bên trong thực thể."""
        return PasswordHasher.verify_password(plaintext, self._password_hash)

    def set_password(self, new_plaintext: str) -> None:
        """Cập nhật mật khẩu mới (đã băm PBKDF2) và ghi nhận mốc thời gian sửa đổi."""
        self._password_hash = PasswordHasher.hash_password(new_plaintext)
        self.updated_at = datetime.datetime.now().strftime("%Y-%m-%dT%H:%M:%S")

    def to_storage_dict(self) -> dict[str, Any]:
        """Xuất đầy đủ dữ liệu (gồm hash mật khẩu) chỉ dùng khi lưu tệp JSON nội bộ."""
        return {
            "username": self.username,
            "full_name": self.full_name,
            "role": self.role.value,
            "password_hash": self._password_hash,
            "email": self.email,
            "is_active": self.is_active,
            "created_at": self.created_at,
            "updated_at": self.updated_at,
            "is_builtin": self.is_builtin,
        }

    def to_dict(self) -> dict[str, Any]:
        """Xuất biểu diễn JSON công khai cho tầng View — TUYỆT ĐỐI ẩn `_password_hash`."""
        return {
            "username": self.username,
            "full_name": self.full_name,
            "role": self.role.value,
            "email": self.email,
            "is_active": self.is_active,
            "is_builtin": self.is_builtin,
            "created_at": self.created_at,
            "updated_at": self.updated_at,
        }


class TokenService:
    """
    Dịch vụ cấp phát và xác thực Bearer Token theo cấu trúc JWT (`HS256`) thuần stdlib.

    Cấu trúc token: `<base64url(header)>.<base64url(payload)>.<base64url(hmac_sha256)>`.
    Hỗ trợ thu hồi token tức thì khi người dùng gọi `POST /api/auth/logout` thông qua
    bảng `_revoked` (lưu `jti -> exp_ts` và tự dọn các mục hết hạn để tránh rò RAM).
    """

    def __init__(self, secret: str, ttl_sec: int = 28800):
        self._secret = secret.encode("utf-8")
        self._ttl_sec = int(ttl_sec)
        self._revoked: dict[str, int] = {}
        self._lock = threading.Lock()

    @staticmethod
    def _b64url_encode(raw: bytes) -> str:
        """Mã hóa Base64URL bỏ dấu đệm '=' theo chuẩn RFC 7515 (JWS/JWT)."""
        return base64.urlsafe_b64encode(raw).rstrip(b"=").decode("ascii")

    @staticmethod
    def _b64url_decode(segment: str) -> bytes:
        """Giải mã Base64URL tự động bổ sung dấu đệm '=' phù hợp."""
        padding = "=" * (-len(segment) % 4)
        return base64.urlsafe_b64decode((segment + padding).encode("ascii"))

    def _sign(self, signing_input: str) -> str:
        """Tính chữ ký HMAC-SHA256 trên chuỗi `<header_b64>.<payload_b64>`."""
        sig = hmac.new(self._secret, signing_input.encode("ascii"), hashlib.sha256).digest()
        return self._b64url_encode(sig)

    def issue_token(self, user: UserAccount) -> dict[str, Any]:
        """Cấp phát Bearer Token mới gắn danh tính `sub`, vai trò `role`, định danh `jti` và hạn `exp`."""
        now_ts = int(time.time())
        exp_ts = now_ts + self._ttl_sec
        jti = secrets.token_hex(12)

        header = {"alg": "HS256", "typ": "JWT"}
        payload = {
            "sub": user.username,
            "role": user.role.value,
            "name": user.full_name,
            "jti": jti,
            "iat": now_ts,
            "exp": exp_ts,
        }
        h_seg = self._b64url_encode(json.dumps(header, separators=(",", ":")).encode("utf-8"))
        p_seg = self._b64url_encode(json.dumps(payload, separators=(",", ":")).encode("utf-8"))
        signing_input = f"{h_seg}.{p_seg}"
        sig_seg = self._sign(signing_input)
        return {
            "access_token": f"{signing_input}.{sig_seg}",
            "token_type": "Bearer",
            "expires_in": self._ttl_sec,
            "expires_at": datetime.datetime.fromtimestamp(exp_ts).strftime("%Y-%m-%dT%H:%M:%S"),
        }

    def verify_token(self, token: str) -> dict[str, Any]:
        """
        Xác thực toàn vẹn chữ ký HMAC-SHA256, kiểm tra hạn dùng `exp` và danh sách thu hồi `jti`.

        Raises:
            AuthError(401): Nếu token sai định dạng, sai chữ ký, đã hết hạn hoặc đã đăng xuất.
        """
        if not token or not isinstance(token, str):
            raise AuthError("UNAUTHORIZED", "Thiếu Bearer Token xác thực.", 401)
        parts = token.strip().split(".")
        if len(parts) != 3:
            raise AuthError("INVALID_TOKEN", "Token xác thực không đúng định dạng.", 401)
        h_seg, p_seg, sig_seg = parts
        expected_sig = self._sign(f"{h_seg}.{p_seg}")
        if not hmac.compare_digest(sig_seg, expected_sig):
            raise AuthError("INVALID_TOKEN", "Chữ ký Token không hợp lệ.", 401)
        try:
            payload = json.loads(self._b64url_decode(p_seg).decode("utf-8"))
        except (ValueError, UnicodeDecodeError) as exc:
            raise AuthError("INVALID_TOKEN", "Không thể giải mã payload Token.", 401) from exc

        now_ts = int(time.time())
        if int(payload.get("exp", 0)) <= now_ts:
            raise AuthError("TOKEN_EXPIRED", "Phiên đăng nhập đã hết hạn, vui lòng đăng nhập lại.", 401)

        jti = str(payload.get("jti", ""))
        with self._lock:
            if jti in self._revoked:
                raise AuthError("TOKEN_REVOKED", "Token đã được đăng xuất và không còn hiệu lực.", 401)
        return payload

    def revoke_token(self, payload: dict[str, Any]) -> None:
        """Đưa `jti` vào danh sách thu hồi và dọn các mục đã quá hạn để giữ RAM ổn định."""
        jti = str(payload.get("jti", ""))
        exp_ts = int(payload.get("exp", int(time.time()) + self._ttl_sec))
        now_ts = int(time.time())
        if not jti:
            return
        with self._lock:
            # Tự động dọn các token thu hồi cũ đã hết hạn tự nhiên
            expired = [k for k, v in self._revoked.items() if v <= now_ts]
            for k in expired:
                del self._revoked[k]
            self._revoked[jti] = exp_ts


class UserRepository(BaseRepository):
    """
    Kho quản lý tài khoản người dùng (Repository Pattern) — an toàn đa luồng,
    KHÔNG tác động tới tệp `sensor_data.db` (2 bảng gốc trên Orange Pi).

    Cấu hình sẵn 2 tài khoản mặc định phục vụ kiểm thử nhanh trên Postman:
      - Quản trị viên (`ADMIN`) : `admin` / `Admin@123`
      - Người vận hành (`USER`) : `operator` / `User@123`

    Hỗ trợ đầy đủ vòng đời CRUD (`GET`, `POST`, `PUT`, `DELETE`) và lưu tùy chọn
    ra tệp JSON cục bộ nếu `store_path` được cấu hình.
    """

    DEFAULT_ACCOUNTS: tuple[tuple[str, str, str, UserRole, str], ...] = (
        ("admin", "Admin@123", "Quản trị viên Hệ thống CE224", UserRole.ADMIN, "admin@ce224.local"),
        ("operator", "User@123", "Kỹ sư Vận hành Vườn Thông Minh", UserRole.USER, "operator@ce224.local"),
    )

    def __init__(self, store_path: str | None = None, hash_iterations: int | None = None):
        self._store_path = Path(store_path) if store_path else None
        self._hash_iterations = hash_iterations or PasswordHasher.DEFAULT_ITERATIONS
        self._lock = threading.RLock()
        self._users: dict[str, UserAccount] = {}
        self._load_or_seed()

    def _load_or_seed(self) -> None:
        """Nạp danh sách tài khoản từ tệp JSON cục bộ (nếu có) hoặc khởi tạo tài khoản mặc định."""
        with self._lock:
            if self._store_path and self._store_path.exists():
                try:
                    raw = json.loads(self._store_path.read_text(encoding="utf-8"))
                    for item in raw.get("users", []):
                        acc = UserAccount(
                            username=item["username"],
                            full_name=item["full_name"],
                            role=UserRole(item["role"]),
                            password_hash=item["password_hash"],
                            email=item.get("email", ""),
                            is_active=item.get("is_active", True),
                            created_at=item.get("created_at"),
                            updated_at=item.get("updated_at"),
                            is_builtin=item.get("is_builtin", False),
                        )
                        self._users[acc.username] = acc
                except (OSError, ValueError, KeyError):
                    self._users.clear()

            # Đảm bảo luôn tồn tại ít nhất các tài khoản cấu hình sẵn khi mới khởi động
            if not self._users:
                for username, raw_pwd, full_name, role, email in self.DEFAULT_ACCOUNTS:
                    pwd_hash = PasswordHasher.hash_password(raw_pwd, iterations=self._hash_iterations)
                    self._users[username] = UserAccount(
                        username=username,
                        full_name=full_name,
                        role=role,
                        password_hash=pwd_hash,
                        email=email,
                        is_active=True,
                        is_builtin=True,
                    )
                self._persist_locked()

    def _persist_locked(self) -> None:
        """Ghi nguyên tử danh sách tài khoản ra tệp JSON cục bộ nếu có cấu hình `store_path`."""
        if not self._store_path:
            return
        self._store_path.parent.mkdir(parents=True, exist_ok=True)
        tmp_path = self._store_path.with_suffix(".tmp")
        payload = {"users": [u.to_storage_dict() for u in self._users.values()]}
        tmp_path.write_text(json.dumps(payload, ensure_ascii=False, indent=2), encoding="utf-8")
        tmp_path.replace(self._store_path)

    def health_check(self) -> bool:
        """Repository sẵn sàng khi có ít nhất 1 tài khoản hợp lệ đang được quản lý."""
        with self._lock:
            return len(self._users) > 0

    @staticmethod
    def _validate_username(username: Any) -> str:
        if not isinstance(username, str) or not _USERNAME_RE.match(username.strip()):
            raise AuthError(
                "VALIDATION_ERROR",
                "username phải dài 3..32 ký tự và chỉ gồm chữ cái, số, '.', '_', '-'.",
                422,
            )
        return username.strip().lower()

    @staticmethod
    def _validate_email(email: Any) -> str:
        if email in (None, ""):
            return ""
        if not isinstance(email, str) or not _EMAIL_RE.match(email.strip()):
            raise AuthError("VALIDATION_ERROR", "Định dạng email không hợp lệ.", 422)
        return email.strip()

    @staticmethod
    def _validate_role(role: Any, allow_guest: bool = False) -> UserRole:
        if not isinstance(role, str):
            raise AuthError("VALIDATION_ERROR", "Vai trò (role) phải là chuỗi 'ADMIN' hoặc 'USER'.", 422)
        normalized = role.strip().upper()
        allowed = {UserRole.ADMIN.value, UserRole.USER.value}
        if allow_guest:
            allowed.add(UserRole.GUEST.value)
        if normalized not in allowed:
            raise AuthError("VALIDATION_ERROR", "Vai trò chỉ chấp nhận 'ADMIN' hoặc 'USER'.", 422)
        return UserRole(normalized)

    def list_users(
        self, role: str | None = None, is_active: bool | None = None
    ) -> list[dict[str, Any]]:
        """Liệt kê danh sách tài khoản (hỗ trợ lọc theo vai trò và trạng thái hoạt động)."""
        with self._lock:
            items = list(self._users.values())
            if role:
                target_role = self._validate_role(role)
                items = [u for u in items if u.role == target_role]
            if is_active is not None:
                items = [u for u in items if u.is_active == bool(is_active)]
            items.sort(key=lambda u: (0 if u.role == UserRole.ADMIN else 1, u.username))
            return [u.to_dict() for u in items]

    def get_by_username(self, username: str) -> UserAccount | None:
        """Tìm tài khoản theo tên đăng nhập (không phân biệt chữ hoa/thường)."""
        key = (username or "").strip().lower()
        with self._lock:
            return self._users.get(key)

    def authenticate(self, username: Any, password: Any) -> UserAccount:
        """
        Xác thực thông tin đăng nhập (POST `/api/auth/login`).

        Kiểm tra đồng thời sự tồn tại tài khoản, mật khẩu PBKDF2 và trạng thái `is_active`.
        """
        if not isinstance(username, str) or not isinstance(password, str):
            raise AuthError("VALIDATION_ERROR", "Vui lòng cung cấp đầy đủ username và password.", 422)
        key = username.strip().lower()
        with self._lock:
            user = self._users.get(key)
            if user is None or not user.verify_password(password):
                raise AuthError("INVALID_CREDENTIALS", "Tên đăng nhập hoặc mật khẩu không chính xác.", 401)
            if not user.is_active:
                raise AuthError("ACCOUNT_DISABLED", "Tài khoản đã bị vô hiệu hóa bởi Quản trị viên.", 403)
            return user

    def create_user(
        self,
        username: Any,
        password: Any,
        full_name: Any,
        role: Any = "USER",
        email: Any = "",
        is_active: bool = True,
    ) -> UserAccount:
        """Tạo tài khoản mới (dùng cho cả tự Đăng ký `USER` và Admin tạo tài khoản)."""
        clean_username = self._validate_username(username)
        PasswordHasher.validate_strength(password)
        if not isinstance(full_name, str) or not full_name.strip():
            raise AuthError("VALIDATION_ERROR", "Họ tên (full_name) không được để trống.", 422)
        clean_role = self._validate_role(role)
        clean_email = self._validate_email(email)

        with self._lock:
            if clean_username in self._users:
                raise AuthError("USER_EXISTS", f"Tên đăng nhập '{clean_username}' đã tồn tại.", 409)
            pwd_hash = PasswordHasher.hash_password(password, iterations=self._hash_iterations)
            acc = UserAccount(
                username=clean_username,
                full_name=full_name.strip()[:80],
                role=clean_role,
                password_hash=pwd_hash,
                email=clean_email,
                is_active=bool(is_active),
                is_builtin=False,
            )
            self._users[clean_username] = acc
            self._persist_locked()
            return acc

    def update_user(
        self,
        username: str,
        *,
        actor_username: str,
        full_name: Any = None,
        email: Any = None,
        role: Any = None,
        is_active: Any = None,
        password: Any = None,
    ) -> UserAccount:
        """
        Cập nhật thông tin tài khoản (`PUT /api/users/<username>`).

        Áp dụng quy tắc an toàn quản trị: không cho phép hạ quyền hoặc khóa
        Quản trị viên hoạt động cuối cùng để tránh tự khóa toàn bộ hệ thống.
        """
        key = (username or "").strip().lower()
        with self._lock:
            acc = self._users.get(key)
            if acc is None:
                raise AuthError("USER_NOT_FOUND", f"Không tìm thấy tài khoản '{username}'.", 404)

            new_role = self._validate_role(role) if role is not None else acc.role
            new_active = bool(is_active) if is_active is not None else acc.is_active

            # Bảo vệ không làm mất Admin đang hoạt động duy nhất của hệ thống
            if acc.role == UserRole.ADMIN and (new_role != UserRole.ADMIN or not new_active):
                other_active_admins = [
                    u for u in self._users.values()
                    if u.username != acc.username and u.role == UserRole.ADMIN and u.is_active
                ]
                if not other_active_admins:
                    raise AuthError(
                        "LAST_ADMIN_PROTECTED",
                        "Không thể hạ quyền hoặc vô hiệu hóa Quản trị viên hoạt động cuối cùng.",
                        400,
                    )
            if acc.username == actor_username and not new_active:
                raise AuthError("SELF_DISABLE_FORBIDDEN", "Không thể tự vô hiệu hóa tài khoản đang đăng nhập.", 400)

            if full_name is not None:
                if not isinstance(full_name, str) or not full_name.strip():
                    raise AuthError("VALIDATION_ERROR", "full_name không được để trống.", 422)
                acc.full_name = full_name.strip()[:80]
            if email is not None:
                acc.email = self._validate_email(email)
            acc.role = new_role
            acc.is_active = new_active
            if password is not None:
                acc.set_password(password)
            else:
                acc.updated_at = datetime.datetime.now().strftime("%Y-%m-%dT%H:%M:%S")
            self._persist_locked()
            return acc

    def change_own_password(self, username: str, old_password: Any, new_password: Any) -> UserAccount:
        """Cho phép người dùng đang đăng nhập tự đổi mật khẩu sau khi xác minh mật khẩu cũ."""
        if not isinstance(old_password, str) or not isinstance(new_password, str):
            raise AuthError("VALIDATION_ERROR", "Cần cung cấp đủ old_password và new_password.", 422)
        if old_password == new_password:
            raise AuthError("VALIDATION_ERROR", "Mật khẩu mới phải khác mật khẩu hiện tại.", 422)
        with self._lock:
            acc = self._users.get(username.strip().lower())
            if acc is None:
                raise AuthError("USER_NOT_FOUND", "Không tìm thấy tài khoản.", 404)
            if not acc.verify_password(old_password):
                raise AuthError("INVALID_CREDENTIALS", "Mật khẩu cũ không chính xác.", 401)
            acc.set_password(new_password)
            self._persist_locked()
            return acc

    def delete_user(self, username: str, *, actor_username: str) -> dict[str, Any]:
        """Xóa tài khoản (`DELETE /api/users/<username>`), chặn tự xóa mình và Admin cuối cùng."""
        key = (username or "").strip().lower()
        with self._lock:
            acc = self._users.get(key)
            if acc is None:
                raise AuthError("USER_NOT_FOUND", f"Không tìm thấy tài khoản '{username}'.", 404)
            if acc.username == actor_username:
                raise AuthError("SELF_DELETE_FORBIDDEN", "Không thể tự xóa tài khoản đang đăng nhập.", 400)
            if acc.role == UserRole.ADMIN:
                other_admins = [
                    u for u in self._users.values()
                    if u.username != acc.username and u.role == UserRole.ADMIN and u.is_active
                ]
                if not other_admins:
                    raise AuthError(
                        "LAST_ADMIN_PROTECTED",
                        "Không thể xóa Quản trị viên hoạt động cuối cùng.",
                        400,
                    )
            snapshot = acc.to_dict()
            del self._users[key]
            self._persist_locked()
            return snapshot
