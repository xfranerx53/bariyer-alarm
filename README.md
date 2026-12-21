# bariyer-alarm
Panel: https://xfranerx53.github.io/bariyer-alarm/

Opax ABT-i100 bariyer + 1 adet ESP32 (bariyere 60 m kabloyla bağlı) + Firebase + GitHub Pages paneli.

- `index.html`: kontrol paneli (GitHub Pages yayınlar). Telefona uygulama olarak eklenebilir (PWA).
- `manifest.webmanifest`, `sw.js`, simge png dosyaları: PWA dosyaları (simge, tam ekran açılış, çevrimdışı kabuk)
- `alici.ino`: siren tarafındaki ESP32. `secrets.h` repoda yok: `secrets.example.h` örneğini kopyalayıp `secrets.h` yap (bilgisayarında kalır)
- `database.rules.json`: Firebase veritabanı kuralları
- `DURUM.md`: projenin güncel durumu. Yeni bir Claude sohbetine bu repoyu verirsen buradan devam eder.
