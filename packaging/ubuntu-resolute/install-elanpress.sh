#!/usr/bin/env bash
set -Eeuo pipefail

# Build and install the local libfprint package containing elanpress.
# This script deliberately supports only Ubuntu Resolute (and derivatives
# reporting the same Ubuntu base codename and package ABI).

readonly EXPECTED_CODENAME="resolute"
readonly SOURCE_URL="https://salsa.debian.org/ubuntu-dev-team/libfprint.git"
readonly SOURCE_COMMIT="7d4467c2f54a176e561bb9895f5b6bb8e13338c6"
readonly EXPECTED_VERSION="1:1.95.1+tod1-0ubuntu2"
readonly LOCAL_VERSION="1:1.95.1+tod1-0ubuntu2+elanpress1"
readonly PACKAGE_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
readonly PROJECT_ROOT="$(cd -- "$PACKAGE_DIR/../.." && pwd)"
readonly OUTPUT_DIR="$PACKAGE_DIR/packages"
readonly WORK_ROOT="${XDG_CACHE_HOME:-$HOME/.cache}/elanpress-libfprint"

BUILD_ONLY=0
CONFIGURE_PAM=1
ENROLL=1

usage() {
  cat <<'EOF'
Uso: sudo? no — ejecutar como usuario normal:
  ./packaging/ubuntu-resolute/install-elanpress.sh [opciones]

Construye los paquetes locales libfprint para Ubuntu Resolute, los instala,
instala fprintd/PAM, ofrece enrolar una huella y habilita el perfil PAM fprintd.
Solicitará sudo cuando haga falta.

Opciones:
  --build-only       Solo construir los .deb; no instala ni cambia PAM.
  --no-pam           Instala libfprint, pero no configura fprintd/PAM ni enrola.
  --no-enroll        Instala/configura fprintd y PAM, sin iniciar enrolamiento.
  -h, --help         Mostrar esta ayuda.
EOF
}

die() { printf 'Error: %s\n' "$*" >&2; exit 1; }
info() { printf '\n==> %s\n' "$*"; }
need_command() { command -v "$1" >/dev/null 2>&1 || die "Falta el comando '$1'."; }

while (($#)); do
  case "$1" in
    --build-only) BUILD_ONLY=1; CONFIGURE_PAM=0; ENROLL=0 ;;
    --no-pam) CONFIGURE_PAM=0; ENROLL=0 ;;
    --no-enroll) ENROLL=0 ;;
    -h|--help) usage; exit 0 ;;
    *) die "Opción desconocida: $1 (usa --help)." ;;
  esac
  shift
done

[[ $EUID -ne 0 ]] || die "No ejecutes el script como root; úsalo como usuario normal y se solicitará sudo para las operaciones del sistema."
[[ -r /etc/os-release ]] || die "No se pudo identificar la distribución."
# shellcheck disable=SC1091
source /etc/os-release
[[ "${ID:-}" == ubuntu || " ${ID_LIKE:-} " == *" ubuntu "* ]] || die "Distribución no reconocida como Ubuntu o derivada de Ubuntu."
[[ "${UBUNTU_CODENAME:-${VERSION_CODENAME:-}}" == "$EXPECTED_CODENAME" ]] || die "Este parche solo fue validado para Ubuntu Resolute (base '$EXPECTED_CODENAME'); sistema detectado: ${PRETTY_NAME:-desconocido}. No se harán cambios."
[[ "$(dpkg --print-architecture)" == amd64 ]] || die "La compilación y los paquetes disponibles están validados solo para amd64."

for package in libfprint-2-2 libfprint-2-tod1; do
  installed_version="$(dpkg-query -W -f='${Version}' "$package" 2>/dev/null || true)"
  if [[ -n "$installed_version" && "$installed_version" != "$EXPECTED_VERSION" && "$installed_version" != "$LOCAL_VERSION" ]]; then
    die "$package tiene versión $installed_version; esta receta solo se validó con $EXPECTED_VERSION (o $LOCAL_VERSION). No se intentará reemplazarla."
  fi
done

need_command sudo
need_command dpkg-query
need_command apt-get

mkdir -p "$WORK_ROOT" "$OUTPUT_DIR"
WORK_DIR="$(mktemp -d "$WORK_ROOT/build.XXXXXXXX")"
cleanup() {
  if [[ -n "${WORK_DIR:-}" && -d "$WORK_DIR" ]]; then
    rm -rf -- "$WORK_DIR"
  fi
}
trap cleanup EXIT

info "Instalando herramientas base de compilación desde los repositorios configurados"
sudo apt-get update
sudo apt-get install -y --no-install-recommends git devscripts equivs build-essential ca-certificates

info "Descargando la fuente Ubuntu validada ($SOURCE_COMMIT)"
git clone --filter=blob:none "$SOURCE_URL" "$WORK_DIR/source"
git -C "$WORK_DIR/source" checkout --detach "$SOURCE_COMMIT"
source_version="$(sed -n '1s/^libfprint (\([^)]*\)).*/\1/p' "$WORK_DIR/source/debian/changelog")"
[[ "$source_version" == "$EXPECTED_VERSION" ]] || die "Versión fuente inesperada: $source_version"

info "Aplicando los parches elanpress del proyecto"
git -C "$WORK_DIR/source" apply "$PACKAGE_DIR/0001-elanpress.patch"
git -C "$WORK_DIR/source" apply "$PACKAGE_DIR/0002-local-build-version.patch"

info "Resolviendo e instalando automáticamente Build-Depends del paquete"
(
  cd "$WORK_DIR"
  sudo mk-build-deps --install --remove --tool 'apt-get -y --no-install-recommends' \
    "$WORK_DIR/source/debian/control"
)

info "Compilando paquetes binarios con dos trabajos; se omiten tests de empaquetado y documentación"
(
  cd "$WORK_DIR/source"
  DEB_BUILD_OPTIONS='parallel=2 nocheck nodoc' dpkg-buildpackage -B -us -uc
)

readonly CORE_DEB="$WORK_DIR/libfprint-2-2_${LOCAL_VERSION#*:}_amd64.deb"
readonly TOD_DEB="$WORK_DIR/libfprint-2-tod1_${LOCAL_VERSION#*:}_amd64.deb"
[[ -f "$CORE_DEB" && -f "$TOD_DEB" ]] || die "La compilación no produjo los dos paquetes esperados. Revisa la salida anterior."

info "Guardando los .deb construidos en $OUTPUT_DIR"
cp -f -- "$CORE_DEB" "$TOD_DEB" "$OUTPUT_DIR/"

if ((BUILD_ONLY)); then
  info "Compilación completada. No se instaló ni configuró nada del sistema."
  printf 'Paquetes: %s\n' "$OUTPUT_DIR"
  exit 0
fi

info "Instalando libfprint local; APT resolverá dependencias y ejecutará triggers"
sudo apt-get install -y "$OUTPUT_DIR/$(basename -- "$CORE_DEB")" "$OUTPUT_DIR/$(basename -- "$TOD_DEB")"

if ((CONFIGURE_PAM)); then
  info "Instalando fprintd y el módulo PAM oficial de Ubuntu"
  sudo apt-get install -y fprintd libpam-fprintd

  info "Reiniciando fprintd para que cargue la biblioteca libfprint recién instalada"
  sudo systemctl restart fprintd

  if ((ENROLL)); then
    username="${SUDO_USER:-$USER}"
    [[ -n "$username" ]] || die "No se pudo determinar el usuario para enrolar."
    info "Enrolamiento interactivo para el usuario '$username'"
    printf 'Sigue las indicaciones de fprintd y coloca el mismo dedo en cada solicitud.\n'
    fprintd-enroll --finger right-index-finger "$username"
    fprintd-list "$username"
  fi

  info "Habilitando el perfil PAM fprintd (se conserva el fallback de contraseña de Ubuntu)"
  sudo pam-auth-update --enable fprintd
  info "Configurando tres intentos de huella y timeout de 30 segundos en PAM"
  sudo sh "$PACKAGE_DIR/configure-pam-fingerprint.sh"
fi

info "Instalación terminada"
username="${SUDO_USER:-$USER}"
printf 'La base de huellas del driver press es independiente de la del driver swipe.\n'
if ((CONFIGURE_PAM)); then
  if ((ENROLL)); then
    printf '\nPara validar la huella enrolada por el script:\n'
    printf '  fprintd-list %q\n' "$username"
    printf '  fprintd-verify --finger right-index-finger %q\n' "$username"
  else
    printf '\nPara validar el driver y enrolar (si aún no hay huellas en ElanTech press-type):\n'
    printf '  fprintd-list %q\n' "$username"
    printf '  fprintd-enroll --finger right-index-finger %q\n' "$username"
    printf '  fprintd-verify --finger right-index-finger %q\n' "$username"
  fi
  printf 'El script configuró PAM; el login real aún debe probarse en la pantalla de inicio.\n'
else
  printf '\nComandos manuales para validar el driver; --no-pam no instala fprintd ni reinicia el servicio:\n'
  printf '  sudo apt-get install fprintd  # solo si fprintd no está instalado\n'
  printf '  sudo systemctl restart fprintd\n'
  printf '  fprintd-list %q\n' "$username"
  printf '  fprintd-enroll --finger right-index-finger %q  # si aún no hay huellas en ElanTech press-type\n' "$username"
  printf '  fprintd-verify --finger right-index-finger %q\n' "$username"
  printf 'PAM no se modificó. Para habilitarlo después de validar fprintd y conservar la contraseña como alternativa:\n'
  printf '  sudo pam-auth-update --enable fprintd\n'
  printf '  sudo sh %q\n' "$PACKAGE_DIR/configure-pam-fingerprint.sh"
  printf 'Después, prueba SDDM iniciando la autenticación (Enter) y colocando el dedo cuando lo solicite.\n'
fi
printf 'Rollback documentado en: %s/rollback/ y pasos en %s/README.md\n' "$PACKAGE_DIR" "$PACKAGE_DIR"
