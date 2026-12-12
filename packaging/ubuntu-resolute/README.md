# Paquetes de prueba para Kubuntu Resolute

Esta receta construye paquetes locales de libfprint con `elanpress` sobre la fuente Ubuntu exacta del sistema. No instala nada: los `.deb` de prueba están en `packages/` y se ignoran en Git. Los paquetes oficiales instalados para rollback están en `rollback/` y también se ignoran.

## Instalación automatizada (una ejecución)

Para un Ubuntu Resolute amd64 (incluidas distribuciones derivadas que reporten base Ubuntu `resolute` y usen el mismo ABI de paquetes), ejecutar desde la raíz del proyecto:

```sh
./packaging/ubuntu-resolute/install-elanpress.sh
```

El script solicita `sudo` para las operaciones que modifican el sistema. Descarga la fuente fijada al commit verificado, aplica los parches del proyecto, instala las herramientas base (incluido `equivs`, requerido por `mk-build-deps`), resuelve e instala los `Build-Depends` declarados por el paquete y compila los `.deb`. En el modo predeterminado instala los paquetes, instala `fprintd` y `libpam-fprintd`, reinicia `fprintd` para que cargue la nueva biblioteca, inicia el enrolamiento del índice derecho para el usuario actual y habilita el perfil PAM oficial de Ubuntu. Después configura `max-tries=3` y `timeout=30` para `pam_fprintd` en `/etc/pam.d/common-auth`; antes guarda una copia en `/etc/pam.d/common-auth.elanpress-backup`. No habilita el modo debug y la ruta PAM conserva la contraseña como alternativa. Al final imprime comandos informativos para listar/enrolar/verificar según las opciones; la verificación y el login real no se ejecutan automáticamente.

El script **no** toca PAM, instala paquetes ni cambia el sistema si se usa `--build-only`; esta opción deja los `.deb` en `packages/`. `--no-pam` instala únicamente los paquetes libfprint, y `--no-enroll` configura fprintd/PAM sin iniciar un nuevo enrolamiento. Se puede ver la ayuda con `--help`.

Por seguridad, el script se detiene antes de cambiar el sistema si la arquitectura no es amd64, la base no es Resolute o las versiones instaladas de libfprint no coinciden con la versión de Ubuntu validada (o con el paquete local ya creado). No es todavía un instalador universal para Noble, Jammy u otras versiones: cada serie necesita fuente, ABI, parches y pruebas propios. Requiere conexión a Internet, repositorios APT funcionales y autorización sudo. La compilación omite la suite de pruebas del empaquetado (`nocheck`); no sustituye la verificación manual de enrolamiento/lectura.

El perfil PAM lo administra `pam-auth-update`; se recomienda conservar siempre un método alternativo de contraseña. Para volver a fijar los dos parámetros después de una regeneración de PAM, ejecutar `sudo sh packaging/ubuntu-resolute/configure-pam-fingerprint.sh`. Para retirar el perfil, ejecutar `sudo pam-auth-update --disable fprintd`. Para restaurar las bibliotecas oficiales, seguir la sección [Rollback](#rollback).

Con `--no-pam`, el instalador solo compila e instala libfprint y deja PAM intacto. Al terminar muestra los pasos manuales para ejecutar como el usuario de la sesión; instalar `fprintd` (si hace falta) y reiniciar el servicio requieren `sudo`:

```sh
sudo apt-get install fprintd  # solo si fprintd no está instalado
sudo systemctl restart fprintd
fprintd-list "$USER"
fprintd-enroll --finger right-index-finger "$USER"  # solo si no hay huella en ElanTech press-type
fprintd-verify --finger right-index-finger "$USER"
```

Una huella que estaba registrada bajo el controlador `swipe` no aparece como enrolada para `press-type`; cada controlador mantiene datos compatibles con su propio formato. El enrolamiento es interactivo y requiere levantar por completo el dedo entre etapas.

Después de confirmar `verify-match`, PAM puede habilitarse manualmente (manteniendo el fallback de contraseña) con:

```sh
sudo pam-auth-update --enable fprintd
sudo sh packaging/ubuntu-resolute/configure-pam-fingerprint.sh
```

Para login en SDDM, presionar Enter inicia la conversación PAM; después aparece el prompt para colocar el dedo. El usuario confirmó que el login y el desbloqueo funcionan con ese orden. No se muestra un popup separado de éxito; en SDDM se observa el resultado al pasar a la sesión. El bloque con estos mismos comandos se imprime al final del instalador cuando se usa `--no-pam`.

## Base fuente y parches

La revisión fuente verificada es `7d4467c2f54a176e561bb9895f5b6bb8e13338c6`, cuyo `debian/changelog` declara `1:1.95.1+tod1-0ubuntu2`.

```sh
git clone --depth=1 --branch resolute \
  https://salsa.debian.org/ubuntu-dev-team/libfprint.git \
  /tmp/libfprint-resolute-source
git -C /tmp/libfprint-resolute-source checkout --detach \
  7d4467c2f54a176e561bb9895f5b6bb8e13338c6
git -C /tmp/libfprint-resolute-source apply \
  "$HOME/Fingerprint Sensor/packaging/ubuntu-resolute/0001-elanpress.patch"
git -C /tmp/libfprint-resolute-source apply \
  "$HOME/Fingerprint Sensor/packaging/ubuntu-resolute/0002-local-build-version.patch"
```

`0001` incorpora el controlador y sus registros. `0002` asigna la versión local `1:1.95.1+tod1-0ubuntu2+elanpress1`, superior a la instalada y distinguible del paquete Ubuntu. Es un paquete local de prueba, no un paquete para subir a Ubuntu.

## Descargar build-deps sin instalarlos en el sistema

En este equipo `dpkg-checkbuilddeps -B` indicó que faltaban `debhelper-compat`, `systemd-dev` y `umockdev`. `umockdev` se omite para este build con `nocheck`. Debhelper y systemd-dev, junto con sus dependencias, se descargaron en un cache temporal y se extrajeron en `/tmp`:

```sh
mkdir -p /tmp/libfprint-debdeps/cache/archives/partial
mkdir -p /tmp/libfprint-debdeps/lists/partial
apt-get -y \
  -o Dir::Cache=/tmp/libfprint-debdeps/cache \
  -o Dir::Cache::archives=/tmp/libfprint-debdeps/cache/archives \
  -o Dir::State::lists=/var/lib/apt/lists \
  -o Dir::State::status=/var/lib/dpkg/status \
  -o Debug::NoLocking=1 \
  --download-only install debhelper systemd-dev
mkdir -p /tmp/libfprint-debdeps/root
find /tmp/libfprint-debdeps/cache/archives -type f -name '*.deb' \
  -exec dpkg-deb -x '{}' /tmp/libfprint-debdeps/root \;
```

El shim `udev.pc` usado por Meson ya existe en `~/dev/pkgconfig`; no se copió a `/usr` ni se modificó la configuración APT.

## Construir los `.deb`

Desde la raíz de `/tmp/libfprint-resolute-source`:

```sh
PATH=/tmp/libfprint-debdeps/root/usr/bin:/usr/bin:/bin \
PERL5LIB=/tmp/libfprint-debdeps/root/usr/share/perl5 \
PKG_CONFIG_PATH="$HOME/dev/pkgconfig:/tmp/libfprint-debdeps/root/usr/lib/x86_64-linux-gnu/pkgconfig" \
DEB_BUILD_OPTIONS='parallel=2 nocheck nodoc' \
dpkg-buildpackage -B -us -uc -d
```

`-B` construye los paquetes de arquitectura; `-d` omite la comprobación de dependencias del host porque las herramientas faltantes se usaron desde `/tmp`. `nocheck` omite la suite durante el empaquetado; en cambio, ya pasaron cuatro tests unitarios seleccionados en el build Meson enfocado. La compilación y el empaquetado se ejecutan con dos jobs para limitar memoria.

Los `.deb` resultantes quedan en el directorio padre de la fuente. Para copiarlos al proyecto:

```sh
cp /tmp/libfprint-2-2_1.95.1+tod1-0ubuntu2+elanpress1_amd64.deb \
  "$HOME/Fingerprint Sensor/packaging/ubuntu-resolute/packages/"
cp /tmp/libfprint-2-tod1_1.95.1+tod1-0ubuntu2+elanpress1_amd64.deb \
  "$HOME/Fingerprint Sensor/packaging/ubuntu-resolute/packages/"
```

## Comprobaciones sin instalar

Simulación ejecutada:

```sh
apt-get -s install \
  ./packaging/ubuntu-resolute/packages/libfprint-2-2_1.95.1+tod1-0ubuntu2+elanpress1_amd64.deb \
  ./packaging/ubuntu-resolute/packages/libfprint-2-tod1_1.95.1+tod1-0ubuntu2+elanpress1_amd64.deb
```

Resultado: solo actualiza `libfprint-2-2` y `libfprint-2-tod1`; no propone cambios de dependencias. El `.deb` core incluye el driver compilado y el hwdb incluye `04f3:0c3d`, `0c6e`, `0c4f` y `0c63`.

El empaquetado terminó sin errores, aunque mostró avisos no fatales de `dpkg-shlibdeps` sobre símbolos TOD/plugins y de `dh_girepository` sobre `gir1.2-gusb-1.0-dev`. Estos avisos quedan pendientes de revisión antes de distribuir el paquete fuera de esta prueba local.

## Estado de instalación y prueba fprintd

### Estado confirmado en este equipo (2026-12-12)

Se ejecutó `install-elanpress.sh --no-pam`; los paquetes `libfprint-2-2` y `libfprint-2-tod1` quedaron instalados en `1:1.95.1+tod1-0ubuntu2+elanpress1`. APT mostró una nota de descarga unsandboxed para el `.deb` local, pero la transacción terminó y los paquetes quedaron instalados. La primera consulta mantuvo el daemon activo con la identificación anterior `swipe`; después de `sudo systemctl restart fprintd`, `fprintd-list julio` identificó `ElanTech press-type fingerprint sensor`. La lista actual muestra `left-index-finger`, confirmando que el enrolamiento con el driver press está guardado y visible a través de fprintd.

La ejecución inicial con `--no-pam` dejó PAM intacto. En la actualización posterior, `fprintd-verify --finger left-index-finger julio` devolvió `verify-match (done)`. Después se habilitó el perfil con `sudo pam-auth-update --enable fprintd` y se ejecutó `configure-pam-fingerprint.sh`; `common-auth` quedó con `pam_fprintd.so max-tries=3 timeout=30` seguido de `pam_unix.so nullok try_first_pass`. El fallback de contraseña está presente. El usuario confirmó que el desbloqueo y el login real de SDDM funcionan con esta secuencia: presionar Enter para iniciar autenticación y colocar el dedo cuando aparece el prompt. El journal muestra `Place your left index finger on the fingerprint reader`, seguido de autenticación exitosa, `LoginSucceeded` y apertura de sesión PAM. No hay popup separado de éxito; SDDM continúa al escritorio.

Los dos paquetes locales ya se instalaron mediante APT. La transacción confirmó que solo actualizó `libfprint-2-2` y `libfprint-2-tod1`, y ejecutó los triggers de udev y libc. Después, `fprintd-list julio` encontró el lector `ElanTech press-type fingerprint sensor`.

El enrolamiento mediante fprintd se completó para `julio` con el índice derecho. Los comandos usados fueron:

```sh
fprintd-enroll --finger right-index-finger julio
fprintd-list julio
fprintd-verify --finger right-index-finger julio
```

El enrolamiento aceptó 24 etapas, terminó con `enroll-completed` y `fprintd-list` mostró `right-index-finger`. La verificación terminó con `verify-match (done)`. La impresión serializada por el ejemplo local en `test-storage.variant` no se importó; fprintd generó su propia impresión. Después se habilitó el perfil con `sudo pam-auth-update --enable fprintd`. SDDM incluye `common-auth`, y el stack activo conserva `pam_unix.so` como fallback.

Los últimos logs de SDDM muestran que el greeter solicita el dedo y fprintd inicia la verificación. En tres ventanas, sin embargo, hubo 1.354 `poll: clear` y cero `poll: touch`; los `verify-no-match` posteriores ocurrieron tras cancelaciones por timeout. En esa misma sesión una verificación de `sudo` sí dio `verify-match`. El PAM común quedó configurado con `max-tries=3` y timeout=30, pero no se observó contacto en esas ventanas SDDM.

Como control, `/tmp/pamtester-local/root/usr/bin/pamtester sddm julio authenticate` sí pasó: el driver vio contacto (74.4 %, 83.6 %, 88.2 %), 199 keypoints, score 12 y `verify-match`. Esto confirma que el mismo servicio PAM puede autenticar y que la configuración no está desactivada. La diferencia pendiente es que los intentos reales de SDDM no generaron frames touch. El log del screen locker KDE, separado de SDDM, también registró `verify-match`.

El journal histórico de bloqueo pertenece a `kscreenlocker_greet` (bloqueo de pantalla KDE), no a SDDM: `kde-fingerprint` obtuvo `verify-match`, mientras el servicio paralelo `kde` no pudo reclamar el lector ya ocupado. El usuario confirmó que Enter completó el desbloqueo. Esto coincide con el [reporte KDE #521469](https://bugs.kde.org/show_bug.cgi?id=521469) de Plasma 6.6.4 en Ubuntu 26.04, donde puede hacer falta una confirmación manual después de que PAM acepte la huella. Además, `pam_kwallet5` no recibe la contraseña de la cartera desde la huella. El login SDDM se confirmó posteriormente, según el estado actual arriba.

En aquella ronda se indicó que el debug PAM y un drop-in temporal de fprintd estaban activos. La instalación vigente se hizo con `--no-pam`, que no administra esos archivos; su estado actual no se ha vuelto a inspeccionar y debe comprobarse antes de una nueva captura SDDM. Para revisar los registros después de una prueba, usar `journalctl --since '2 minutes ago' --no-pager | grep -E 'pam_fprintd|pam_kwallet5|sddm'` y `journalctl -u fprintd --since '5 minutes ago' --no-pager | grep -E 'elanpress|poll:|capture gate|score:|match'`. Si esos archivos temporales siguen presentes y se desea retirarlos, ejecutar `sudo sh packaging/ubuntu-resolute/disable-pam-debug.sh` y `sudo sh packaging/ubuntu-resolute/disable-fprintd-debug.sh`; esto conserva timeout y max-tries.

## Rollback

Antes de instalar, las versiones oficiales se descargaron desde los repositorios configurados sin instalarlas:

```sh
cd "$HOME/Fingerprint Sensor/packaging/ubuntu-resolute/rollback"
apt download libfprint-2-2=1:1.95.1+tod1-0ubuntu2 \
  libfprint-2-tod1=1:1.95.1+tod1-0ubuntu2
```

Para restaurarlas si la prueba instalada fallase:

```sh
sudo apt-get install --allow-downgrades --reinstall \
  ./packaging/ubuntu-resolute/rollback/libfprint-2-2_1%3a1.95.1+tod1-0ubuntu2_amd64.deb \
  ./packaging/ubuntu-resolute/rollback/libfprint-2-tod1_1%3a1.95.1+tod1-0ubuntu2_amd64.deb
```

Los dos directorios de `.deb` están excluidos de Git mediante `.gitignore`; no publicar ni subirlos como parte del código fuente.
