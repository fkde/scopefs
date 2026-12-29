#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>
int main(void) {
  int fd = open("src/Allowed.php", O_RDWR);
  char c = 0;
  if (fd < 0 || pread(fd, &c, 1, 0) != 1 || write(1, "ready\n", 6) != 6)
    return 1;
  for (int i = 0; i < 2; ++i) {
    if (read(0, &c, 1) != 1)
      return 2;
    if (pread(fd, &c, 1, i + 1) != -1 || pwrite(fd, "X", 1, 3) != -1)
      return 3;
    if (write(1, "blocked\n", 8) != 8)
      return 4;
  }
  close(fd);
  return 0;
}
