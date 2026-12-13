# Desarrollo y validación de `elanpress`

Este documento registra el origen del código, los cambios locales, la preparación del entorno y las pruebas realizadas para el sensor ElanTech press-type. El estado vigente confirmado al 2026-12-12 se resume abajo; las secciones posteriores conservan también el historial de pruebas anteriores, que no necesariamente describe la configuración PAM vigente.

## Estado de los repositorios

- Proyecto de desarrollo abierto: este directorio (`~/Fingerprint Sensor`). Contiene la copia de `~/dev/fingerprint/libfprint`, incluido `builddir`, el repositorio Git y sus modificaciones locales.
- Repositorio de trabajo original: `~/dev/fingerprint/libfprint`. No se sobrescribió.
- Referencia upstream limpia: `~/dev/fingerprint/libfprint-upstream`, clonada de <https://gitlab.freedesktop.org/libfprint/libfprint.git>. No se modifica durante el desarrollo.
- El `builddir` copiado conserva rutas absolutas de Meson hacia `~/dev/fingerprint/libfprint`; **no usarlo para compilar esta copia**, porque regeneraría/compilaría el árbol original. Para compilar el folder abierto, crear un build nuevo como se indica abajo.
- La base del código local es el commit `6f9479c3d55f847c1b3769f28ceb99227f9858cf` (`synaptics: Add new PID 0x10b`, 2026-09-02), descendiente del tag `v1.94.100` (`80a4b5ec612892c5c056c48dddaa561452cf37ec`) por 10 commits. El upstream limpio estaba en `e7d5dff00aec813df43ed8d13dcd5b5e6ee1ca9b` cuando se clonó.
- Los cambios de `elanpress` no están comprometidos en Git. Revisar `git status` antes de trabajar o copiar cambios.

## Plataforma y sensor

- Plataforma objetivo: Kubuntu 26.04.1 (`resolute`); kernel observado: `7.0.0-48-generic`.
- Sensor USB observado: `04f3:0c3d`, Elan Microelectronics Corp. Dimensiones informadas: `144x64`.
- El ejemplo identifica el controlador como `ElanTech press-type fingerprint sensor`, driver `elanpress`.
- Entorno usado para compilar: Meson 1.10.1, GCC 15.2.0, GLib 2.88.0, GUsb 0.4.9, OpenSSL 3.5.5 y libudev 259.

## Estado vigente: controlador, PAM y login SDDM verificados

- Los paquetes locales Ubuntu `1:1.95.1+tod1-0ubuntu2+elanpress1` se instalaron en este equipo mediante `packaging/ubuntu-resolute/install-elanpress.sh --no-pam`.
- Tras reiniciar `fprintd` con `sudo systemctl restart fprintd`, `fprintd-list julio` identificó el dispositivo como `ElanTech press-type fingerprint sensor` (driver press, no swipe).
- `fprintd-list julio` muestra `left-index-finger` para el sensor press: el enrolamiento con el controlador modificado quedó almacenado y visible desde el servicio real fprintd.
- El usuario confirmó que tanto el login de SDDM como el desbloqueo del equipo funcionan con esta secuencia: presionar Enter para iniciar la autenticación y luego colocar el dedo cuando aparece la indicación. No aparece un popup explícito de éxito; SDDM continúa al escritorio.
- `fprintd-verify --finger left-index-finger julio` devolvió `verify-match (done)` con el enrolamiento actual, confirmando captura y comparación por el driver press instalado.
- Se activó el perfil mediante `sudo pam-auth-update --enable fprintd` y se aplicó `configure-pam-fingerprint.sh`. La comprobación de `common-auth` muestra `pam_fprintd.so max-tries=3 timeout=30` seguido de `pam_unix.so nullok try_first_pass`; se conserva así el fallback de contraseña.
- El journal adjunto de SDDM registra el prompt `Place your left index finger on the fingerprint reader`, seguido por `Authentication ... successful`, `LoginSucceeded` y apertura de sesión PAM. Esto confirma que el greeter de SDDM y el perfil PAM llegan al login exitoso con la interacción indicada.
- No hay razón actual para cambiar el driver por la falta de popup: el driver, `fprintd-verify`, PAM, SDDM y el desbloqueo están funcionando. La solicitud solo aparece después de presionar Enter, que inicia la conversación de autenticación. KWallet puede seguir sin desbloquearse automáticamente porque una huella no proporciona la contraseña de la cartera.
- El script ahora informa los comandos manuales de reinicio, listado, enrolamiento condicional y verificación; en su modo predeterminado también reinicia `fprintd` antes de enrolar.

## Cambios de código para `elanpress`

### Archivos nuevos

- `libfprint/drivers/elanpress.c`: controlador USB, inicialización, captura, enrolamiento, verify/identify, serialización y matching de impresiones.
- `libfprint/drivers/elanpress.h`: tabla de IDs, constantes del protocolo y configuración del controlador.
- `libfprint/drivers/elanpress-match.c` y `.h`: normalización/procesamiento de imágenes, inferencia de contacto y matching geométrico de keypoints.
- `libfprint/drivers/elanpress-sift.c` y `.h`: extracción de características tipo SIFT para las pequeñas imágenes del pad.

### Archivos existentes modificados

- `libfprint/meson.build`: añade las fuentes y el driver `elanpress` al conjunto de drivers.
- `meson.build`: registra `elanpress` en `drivers_info`.
- `libfprint/drivers/elan.h`: retira los PID press-type de la tabla del driver swipe `elan` para que no compitan por ellos.
- `data/autosuspend.hwdb`: mueve esos PID a la sección de `elanpress`.
- `libfprint/drivers/elanpress.c`: durante la depuración se agregaron mensajes `fp_dbg` para imprimir las condiciones de captura, score/calidad, resultado del callback y avance de enrolamiento. Son instrumentación; no alteran los umbrales ni la lógica de decisión.

### Dispositivos registrados

VID `04f3`; PID `0c3d`, `0c6e`, `0c4f` y `0c63`. El `0c3d` usa un umbral de delta por píxel más bajo mediante `driver_data`. El resto usa el umbral normal. La tabla está en `libfprint/drivers/elanpress.h`; los mismos PID se excluyen de `elan.h`.

## Flujo del controlador

1. `open` reclama la interfaz USB 0, solicita dimensiones y configura el umbral específico del PID.
2. La captura enciende el LED, obtiene un frame de fondo y solicita frames sucesivos por USB.
3. La presencia se infiere al comparar cada píxel con el fondo: umbral por píxel y al menos 12 % de cobertura para clasificar `touch`.
4. En enrolamiento se requiere cobertura de al menos 85 % y que la captura se mantenga elegible durante el tiempo de asentamiento (1 s), excepto si una comparación ya alcanza el umbral de matching. Se acepta un frame por pulsación.
5. El frame se resta contra el fondo, se normaliza y se rechaza si su desviación estándar de intensidad es menor que 10. La implementación usa SIFT/keypoints porque el área de imagen es pequeña.
6. Cada etapa debe ser una pulsación separada: el controlador espera 10 lecturas seguidas con cobertura de hasta 2 % antes de aceptar otra pulsación. Durante enrolamiento son 24 etapas.
7. Las impresiones se guardan como datos privados versionados con dimensiones y las imágenes procesadas. El matching verifica que versión y dimensiones sean compatibles.

## Preparación y compilación

La configuración local se hizo con:

```sh
meson setup builddir --prefix=/usr
ninja -C builddir
```

El comando anterior describe la compilación ejecutada en el repositorio original. Para compilar este folder abierto, crear un directorio independiente y mantener `builddir` copiado solo como referencia:

```sh
cd "$HOME/Fingerprint Sensor"
meson setup builddir-local --prefix=/usr
ninja -C builddir-local
```

Esto vuelve a configurar Meson con las rutas de esta copia. Requiere las dependencias del sistema y el `udev.pc` auxiliar descrito arriba. No ejecutar `meson install` si se quiere conservar el sistema base sin cambios.

Durante la configuración, Meson no encontró `udev` bajo el nombre pkg-config solicitado aunque estaba instalado `libudev-dev`. Se creó un `udev.pc` auxiliar de entorno que enlaza con `-ludev` y define `udevdir`. **Ese archivo no es parte del código fuente**. Para revisar un entorno que vuelva a fallar:

```sh
pkg-config --variable=pcfiledir udev
pkg-config --variable=udevdir udev
pkg-config --modversion udev
```

OpenSSL también necesitó instalarse/configurarse antes de la compilación satisfactoria. La compilación local se ejecuta desde `builddir` y no implica instalar sobre `/usr`:

```sh
ninja -C builddir
```

En aquella etapa de compilación local no se ejecutó `meson install`, no se reemplazó la biblioteca del sistema ni se modificaron paquetes, reglas udev globales o archivos PAM. Después se integró e instaló por separado el paquete Ubuntu con `elanpress`, descrito en el historial de esta guía.

## Pruebas realizadas

### Acceso y detección

El lector aparece en `lsusb` como `04f3:0c3d`. Las pruebas se ejecutaron con `builddir/examples/enroll`, que carga la biblioteca local de `builddir`. El dispositivo USB requería privilegios de root en este equipo; fprintd estaba inactivo durante la prueba final.

```sh
cd ~/dev/fingerprint/libfprint
sudo ./builddir/examples/enroll
```

Se seleccionó `6` (right index). El ejemplo indica cuántas etapas lleva. Mantener el proceso activo, levantar completamente el dedo entre etapas y esperar a que el sensor indique que está listo antes de volver a apoyarlo. Ctrl+C cancela la operación; no equivale a un error del sensor.

### Resultado de hardware

El registro del 2026-12-10 confirmó:

- Identificación por el driver `elanpress` y apertura correcta a `144x64`.
- Primera captura aceptada, calidad `51.7` (mínimo `10.0`), etapa `1/24`.
- En un enrolamiento posterior, aceptación de la etapa `24/24`, 24 imágenes guardadas en memoria durante la operación, calidad de la última imagen `52.1`, finalización sin error y mensaje `Print for finger FP_FINGER_RIGHT_INDEX enrolled`.

El primer ensayo se canceló después de la etapa 1. En el ensayo completo el enrolamiento sí concluyó. Los registros mostraron que una pulsación no se considera nueva hasta que se observa el pad despejado durante 10 sondeos consecutivos; mantener el dedo apoyado o volver a tocarlo antes de que el controlador detecte la liberación no suma una etapa.

La compilación local de esa etapa terminó correctamente con Ninja (23 acciones); no se ejecutó la suite automatizada ni se probó verify/identify con la impresión serializada del ejemplo. Más adelante, el paquete integrado se verificó con `fprintd-verify` y login PAM/SDDM, tal como registra el estado vigente al inicio de esta guía.

## Datos locales de la prueba y privacidad

El ejemplo `enroll` no guarda la impresión en el hardware: como el dispositivo no anuncia almacenamiento, su utilidad de ejemplo serializa el print localmente en `test-storage.variant` (ruta relativa al directorio actual). Se creó al ejecutar el ejemplo desde la raíz del repositorio. El aviso inicial `Error loading storage, assuming it is empty` significa que no había un archivo previo; no impidió guardar el resultado final.

Ese archivo contiene datos biométricos. En la revisión del 2026-12-12 se descubrió que había sido incluido en el commit inicial `6581dd1`, pese a la recomendación anterior de no añadirlo. Se eliminó del índice, se añadió a `.gitignore`, se conservó la copia local con permisos `0600`, y se reescribió y actualizó el historial de `main` en `origin` para quitarlo de todos los commits. También se purgó el objeto sensible del repositorio local. Clones anteriores o cachés del servidor podrían conservar copias; el archivo local permanece ignorado y fuera del historial actual.

```sh
chmod 600 test-storage.variant
```

No ejecutar el ejemplo con `sudo` desde el árbol fuente sin considerar que el archivo de datos relativo al directorio puede quedar creado por root. El resultado del ejemplo no registra automáticamente la huella en el almacén de fprintd ni en PAM.

## Pendiente

- Probar identify usando la impresión serializada, así como persistencia y deserialización tras reiniciar el proceso.
- Confirmar si KWallet necesita desbloqueo manual tras un login por huella, ya que PAM no recibe la contraseña de la cartera.
- Revisar y retirar o conservar deliberadamente la instrumentación `fp_dbg` una vez concluida la depuración.

## Mejora opcional de interfaz (fuera del alcance del driver)

Como el driver, `fprintd-verify`, PAM, SDDM y el desbloqueo ya funcionan, la indicación previa “Presiona Enter; cuando aparezca la indicación, coloca tu dedo en el lector” queda como mejora opcional de UX, no como pendiente de soporte biométrico. El driver ya reporta `FP_FINGER_STATUS_NEEDED` durante una operación (por ejemplo, en [elanpress.c](./libfprint/drivers/elanpress.c#L501)); libfprint comunica estado, no texto arbitrario ni una interfaz, y la operación no empieza hasta que PAM llama al servicio. Cambiar el driver no puede mostrar una instrucción antes de Enter; cambiar el prompt de PAM solo afectaría el texto posterior a Enter. Para el aviso previo, SDDM necesita un tema QML propio y el bloqueo de Plasma otra interfaz/tema con `contents/lockscreen/LockScreen.qml`. Evitar editar directamente archivos del sistema para que las actualizaciones no borren el cambio. Véase la [guía oficial de temas Plasma](https://develop.kde.org/docs/plasma/) y la [guía de portado a Plasma 6](https://develop.kde.org/docs/plasma/theme/theme-porting-to-plasma6/).

## Integración posterior con Kubuntu / fprintd

Los pasos de esta sección conservan el historial de la integración. El estado vigente, incluido PAM habilitado y login SDDM confirmado, se resume al comienzo del documento; las observaciones más antiguas de esta sección corresponden a rondas previas.

### Paso 1 completado: inventario de la instalación y PAM

Comandos de lectura usados:

```sh
dpkg-query -W -f='${binary:Package} ${Version}\n' fprintd libpam-fprintd libfprint-2-2 libfprint-2-tod1 sddm
ldd /usr/libexec/fprintd | grep libfprint
sed -n '1,100p' /etc/pam.d/sddm
sed -n '1,100p' /etc/pam.d/common-auth
cat /usr/share/pam-configs/fprintd
```

Resultado observado en Kubuntu Resolute:

- `fprintd` y `libpam-fprintd`: `1.94.5-4`; SDDM: `0.21.0+git20250502.4fe234b-2ubuntu3`.
- `libfprint-2-2` y `libfprint-2-tod1`: `1:1.95.1+tod1-0ubuntu2`. `fprintd` carga ambas bibliotecas, por lo que el paquete a integrar debe conservar la variante TOD de Ubuntu; no basta con copiar una `.so` de la compilación upstream.
- `/etc/pam.d/sddm` incluye `common-auth`; el `common-auth` actual no contiene `pam_fprintd.so`.
- En ese inventario inicial `/usr/share/pam-configs/fprintd` tenía `Default: no` y el perfil aún no estaba activado; se habilitó después en el paso 7.
- `apt-cache showsrc libfprint` no funciona en esta máquina porque no hay URIs `deb-src` habilitadas. No se editaron fuentes APT ni se cambió el sistema para resolverlo.

### Paso 2 completado: fuente exacta del paquete Ubuntu

Para evitar alterar APT, se consultó el repositorio Git de empaquetado y se clonó su rama `resolute` en un directorio temporal:

```sh
git clone --depth=1 --branch resolute \
  https://salsa.debian.org/ubuntu-dev-team/libfprint.git \
  /tmp/libfprint-resolute-source
git -C /tmp/libfprint-resolute-source rev-parse HEAD
head -n 1 /tmp/libfprint-resolute-source/debian/changelog
```

La revisión obtenida es `7d4467c2f54a176e561bb9895f5b6bb8e13338c6`; su changelog declara `1:1.95.1+tod1-0ubuntu2`, igual a lo instalado entonces. No usar la rama genérica `ubuntu` para esta integración: en la consulta apuntaba a la serie `stonking` y versión `1:1.95.2+tod1-1ubuntu1`. En ese momento faltaba probar desde fprintd; la verificación posterior con fprintd y PAM quedó completada en los pasos 5–9 y se resume al inicio.

### Paso 3 completado: parche Ubuntu y compilación aislada

Se aplicaron los seis archivos de `elanpress`, el registro Meson y los cambios de PID/autosuspend sobre la fuente `resolute`. El parche reproducible está en `packaging/ubuntu-resolute/0001-elanpress.patch`; se comprobó aplicándolo a una segunda clonación limpia de la misma revisión.

Comandos usados para preparar y compilar en `/tmp` (el `udev.pc` auxiliar ya existía en `~/dev/pkgconfig`; `PKG_CONFIG_PATH` afecta solo a Meson, no a APT):

```sh
git clone --depth=1 --branch resolute \
  https://salsa.debian.org/ubuntu-dev-team/libfprint.git \
  /tmp/libfprint-resolute-source
git -C /tmp/libfprint-resolute-source checkout --detach \
  7d4467c2f54a176e561bb9895f5b6bb8e13338c6
git -C /tmp/libfprint-resolute-source apply \
  "$HOME/Fingerprint Sensor/packaging/ubuntu-resolute/0001-elanpress.patch"
PKG_CONFIG_PATH="$HOME/dev/pkgconfig" meson setup --wipe \
  /tmp/libfprint-resolute-build /tmp/libfprint-resolute-source \
  --prefix=/usr -Ddrivers=elanpress,elan -Dtod=true \
  -Dgtk-examples=false -Ddoc=false -Dinstalled-tests=false \
  -Dintrospection=false -Dudev_rules=enabled -Dudev_hwdb=enabled
ninja -C /tmp/libfprint-resolute-build -j2
```

En esta sesión `--wipe` se usó porque un intento inicial de configuración sin el shim `udev.pc` dejó el directorio de build creado. Al empezar desde cero se puede omitir `--wipe`.

Resultado: Meson configuró libfprint `1.95.1+tod1`; Ninja compiló los tres fuentes `elanpress`, enlazó `libfprint-2.so.2.0.0` y `libfprint-2-tod.so.1` y completó las 178 acciones con código 0. La selección `elanpress,elan` fue una comprobación enfocada. También se ejecutó el empaquetado Ubuntu `drivers=all` en el paso 4. Cuatro pruebas unitarias (`fpi-device`, `fpi-ssm`, `fpi-assembling` y `fp-context-tod-fake_test_dev_tod_current`) pasaron; los tests del flujo de empaquetado se desactivaron con `nocheck`. La primera configuración sin `PKG_CONFIG_PATH` falló por falta de metadata `udev`; repetir con el shim existente resolvió el problema.

### Paso 4 completado: paquetes Ubuntu locales

La receta completa, incluidos los build-deps descargados y extraídos bajo `/tmp` sin instalarlos, está en [`packaging/ubuntu-resolute/README.md`](./packaging/ubuntu-resolute/README.md). Se aplicaron los parches `0001-elanpress.patch` y `0002-local-build-version.patch`; el segundo usa la versión local superior `1:1.95.1+tod1-0ubuntu2+elanpress1` para distinguir los paquetes de los de Ubuntu.

El empaquetado terminó correctamente con `drivers=all`, generando los paquetes core y TOD. El hwdb empaquetado contiene los cuatro PID de ElanPress y el registro compilado contiene `fpi_device_elanpress_get_type`. Las unidades de ejecución generadas están en `packaging/ubuntu-resolute/packages/`; se guardaron aparte los `.deb` oficiales instalados como rollback. `apt-get -s install` mostró únicamente la actualización de `libfprint-2-2` y `libfprint-2-tod1`, sin cambios adicionales.

### Paso 5 completado: instalación local y detección por fprintd

El usuario instaló interactivamente los dos paquetes locales:

```sh
cd "$HOME/Fingerprint Sensor"
sudo apt-get install \
  ./packaging/ubuntu-resolute/packages/libfprint-2-2_1.95.1+tod1-0ubuntu2+elanpress1_amd64.deb \
  ./packaging/ubuntu-resolute/packages/libfprint-2-tod1_1.95.1+tod1-0ubuntu2+elanpress1_amd64.deb
```

APT confirmó `2 upgraded, 0 newly installed, 0 to remove`; ejecutó los triggers de udev y libc. Después, `dpkg-query` confirmó las versiones `1:1.95.1+tod1-0ubuntu2+elanpress1` de ambas bibliotecas, y `fprintd-list julio` encontró el dispositivo `ElanTech press-type fingerprint sensor`. El servicio fprintd estaba activo. Esto demuestra que el daemon del sistema carga la biblioteca nueva y reconoce el lector.

Se enroló la huella mediante el servicio real de fprintd:

```sh
fprintd-enroll --finger right-index-finger julio
fprintd-list julio
```

Resultado: se aceptaron 24 etapas, el comando terminó con `enroll-completed` y `fprintd-list julio` muestra `#0: right-index-finger` para el lector ElanTech press. La impresión quedó guardada en la base de fprintd, distinta de `test-storage.variant` del ejemplo local. El servicio fprintd estaba activo y cargaba ambas bibliotecas con versión `1:1.95.1+tod1-0ubuntu2+elanpress1`.

En el momento del enrolamiento, PAM aún no se había activado; esa comprobación se registró en el paso 7. SDDM incluye `common-auth`.

### Paso 6 completado: verificación mediante fprintd

Con la impresión ya persistida, se ejecutó:

```sh
fprintd-verify --finger right-index-finger julio
```

El lector informó `Verify result: verify-match (done)`. Esto valida la captura, la impresión persistida y el matching a través de la biblioteca que usa fprintd. PAM permanece intacto.

### Paso 7 completado: habilitar el perfil PAM de huellas

El usuario habilitó el perfil de Ubuntu con:

```sh
sudo pam-auth-update --enable fprintd
```

La configuración de esa ronda inició con `pam_fprintd.so max-tries=1 timeout=10` seguido por `pam_unix.so nullok try_first_pass`, conservando la contraseña como fallback. `/etc/pam.d/sddm` incluye `common-auth` y `fprintd-list julio` mostraba entonces `right-index-finger`. Tras el primer timeout, el límite se aumentó a 30 s. El estado actual de la depuración temporal se inspeccionó el 2026-12-12 y se registra al final de esta sección.

### Paso 8 completado: coincidencia PAM en la pantalla de bloqueo KDE

El registro compartido pertenece a `kscreenlocker_greet` (bloqueo de pantalla KDE), no al greeter SDDM. A las 21:46:35 `pam_fprintd(kde-fingerprint:auth)` informó `Verify result: verify-match (done: 1)`: la huella sí fue reconocida por PAM. La autenticación paralela `kde` informó `Device was already claimed`, pero el servicio dedicado `kde-fingerprint` completó la lectura. El journal no demuestra por sí solo que la interfaz terminara de desbloquear.

El aviso `pam_kwallet5 ... Couldn't get password (it is empty)` es aparte: la huella no proporciona la contraseña que KWallet usa para descifrar la cartera. El usuario confirmó que pulsar Enter permitió completar el desbloqueo. Esto coincide con un reporte de Plasma 6.6.4 en Ubuntu 26.04: PAM acepta la huella, pero el lock screen requiere Enter o pulsar el botón para finalizar. [Reporte KDE #521469](https://bugs.kde.org/show_bug.cgi?id=521469)

### Paso 9 completado: control del mismo PAM de SDDM

Se ejecutó una prueba del servicio PAM sin cerrar la sesión:

```sh
/tmp/pamtester-local/root/usr/bin/pamtester sddm julio authenticate
```

La salida fue `pamtester: successfully authenticated`. En las trazas del driver, las primeras lecturas estaban despejadas; luego apareció contacto (74.4 %, 83.6 %, 88.2 %), 199 keypoints y score 12. El journal terminó con `Verify result: verify-match (done: 1)`. Esto demuestra que el lector, la impresión y la pila PAM `sddm` pueden autenticar juntos.

### Intentos iniciales de SDDM antes de la confirmación actual

En el log real de SDDM, el greeter sí envió `Place your right index finger on the fingerprint reader`, pero fprintd registró 1.354 `poll: clear` y cero `poll: touch` durante tres ventanas. Los `verify-no-match` finales ocurrieron después de cancelar la operación por timeout, no después de comparar una huella. En esa misma sesión, una autenticación `sudo` anterior sí terminó en `verify-match`. El perfil actual ya tiene `max-tries=3` y `timeout=30`; en los intentos fallidos no llegó un evento de contacto que permitiera usar los reintentos.

En esos intentos iniciales el driver vio el pad despejado; no hubo lectura que el matcher pudiera aceptar o rechazar. Los intentos posteriores documentados abajo sí completaron el login. El texto de la página Users de System Settings (“Logging into the system with your fingerprint is not yet supported”) es un aviso genérico de Plasma, no una detección del estado del lector; se ha reportado ese texto como incorrecto en Debian. [Bug Debian #1109740](https://bugs.debian.org/1109740).

### Resultado actual de SDDM

En la prueba posterior, el usuario inició la autenticación presionando Enter; SDDM mostró `Place your left index finger on the fingerprint reader`. Después de colocar el dedo, el greeter registró `Authentication ... successful`, emitió `LoginSucceeded` y abrió la sesión PAM. El usuario confirmó que el mismo orden (Enter y luego dedo) también desbloquea el equipo. No aparece un popup independiente de éxito: el prompt de huella inicia la autenticación y el greeter pasa al escritorio al terminar. Este flujo funciona; cualquier cambio para solicitar la huella antes de Enter o añadir feedback visual sería una mejora de UX independiente del driver.

En la configuración inspeccionada el 2026-12-12 no había `debug=on` en `/etc/pam.d/common-auth` (solo el marcador inactivo `# debug`) ni drop-in de fprintd en `/etc/systemd/system/fprintd.service.d`; `systemctl show` reportó vacíos `DropInPaths` y `Environment`. Por tanto, no había depuración temporal PAM/fprintd activa que retirar. El timeout de 30 y `max-tries=3` siguen configurados. Para futuras capturas se pueden recoger:

```sh
journalctl --since '2 minutes ago' --no-pager | grep -E 'pam_fprintd|pam_kwallet5|sddm'
journalctl -u fprintd --since '5 minutes ago' --no-pager | grep -E 'elanpress|poll:|capture gate|score:|match'
```

Si se vuelve a activar el debug para otra investigación, retirarlo conservando timeout y max-tries:

```sh
sudo sh packaging/ubuntu-resolute/disable-pam-debug.sh
sudo sh packaging/ubuntu-resolute/disable-fprintd-debug.sh
```

Para revertir `max-tries=3`, restaurar `/etc/pam.d/common-auth.elanpress-maxtries-backup`. Para desactivar por completo el perfil, usar `sudo pam-auth-update --disable fprintd`. KWallet puede seguir requiriendo la contraseña de sesión.
