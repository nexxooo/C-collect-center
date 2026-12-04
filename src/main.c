#define _POSIX_C_SOURCE 200809L

#include "main.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include "affichage.h"
#include "colis.h"
#include "tri.h"

static volatile sig_atomic_t arret_main = 0;

static void gestionnaire_arret_main(int sig) {
  (void)sig;
  arret_main = 1;
}

int installer_signaux_main(void) {
  struct sigaction sa;
  sa.sa_handler = gestionnaire_arret_main;
  sigemptyset(&sa.sa_mask);
  sa.sa_flags = 0; /* Pas de SA_RESTART pour interrompre la saisie clavier */

  if (sigaction(SIGUSR1, &sa, NULL) == -1) {
    perror("sigaction SIGUSR1 main");
    return -1;
  }
  if (sigaction(SIGINT, &sa, NULL) == -1) {
    perror("sigaction SIGINT main");
    return -1;
  }
  if (sigaction(SIGTERM, &sa, NULL) == -1) {
    perror("sigaction SIGTERM main");
    return -1;
  }

  /* Évite qu'un écriture sur un pipe fermé ne tue le processus */
  sa.sa_handler = SIG_IGN;
  if (sigaction(SIGPIPE, &sa, NULL) == -1) {
    perror("sigaction SIGPIPE main");
    return -1;
  }

  return 0;
}

/*
 * Lit une ligne terminée par '\n' ou EOF sur fd.
 * Retourne la longueur lue (>0), 0 si EOF, ou -1 si interrompu par un signal.
 */
int lire_ligne_fd(int fd, char *buffer, size_t taille_max) {
  size_t i = 0;
  char c;

  if (taille_max == 0) {
    return -1;
  }

  while (i < taille_max - 1) {
    ssize_t n = read(fd, &c, 1);
    if (n == 1) {
      if (c == '\r') {
        continue;
      }
      if (c == '\n') {
        break;
      }
      buffer[i++] = c;
    } else if (n == 0) {
      if (i == 0) {
        return 0; /* EOF */
      }
      break;
    } else {
      if (errno == EINTR) {
        return -1;
      }
      perror("read");
      return -1;
    }
  }

  buffer[i] = '\0';
  return (int)i;
}

static int ecrire_ligne_fifo(int fd, const char *ligne) {
  char paquet[TAILLE_LIGNE];
  int len = snprintf(paquet, sizeof(paquet), "%s\n", ligne);
  if (len < 0 || (size_t)len >= sizeof(paquet)) {
    fprintf(stderr, "[Main] Ligne trop longue, ignoree.\n");
    return -1;
  }

  ssize_t total = 0;
  while (total < len) {
    ssize_t n = write(fd, paquet + total, (size_t)(len - total));
    if (n == -1) {
      if (errno == EINTR && !arret_main) {
        continue;
      }
      return -1;
    }
    total += n;
  }
  return 0;
}

void boucle_commandes_main(int fd_fifo_tri) {
  char ligne[TAILLE_LIGNE];

  printf("Centre de tri demarre (objectif : %d colis).\n", OBJECTIF_COLIS);
  printf("Commandes disponibles :\n");
  printf("  COLIS <id> <A|B|C> <poids>\n");
  printf("  ETAT\n");
  printf("  QUIT\n");
  fflush(stdout);

  while (!arret_main) {
    int n = lire_ligne_fd(STDIN_FILENO, ligne, sizeof(ligne));
    if (n < 0) {
      break; /* Interrompu par SIGUSR1 (objectif atteint) ou SIGINT */
    }
    if (n == 0) {
      /* Fin de stdin : on demande l'arrêt proprement */
      ecrire_ligne_fifo(fd_fifo_tri, "QUIT");
      break;
    }
    if (ligne[0] == '\0') {
      continue;
    }

    if (ecrire_ligne_fifo(fd_fifo_tri, ligne) == -1) {
      break;
    }

    if (analyser_commande(ligne, NULL) == CMD_QUIT) {
      break;
    }
  }
}

static void nettoyer_fifos(void) {
  unlink(FIFO_MAIN_TRI);
  unlink(FIFO_TRI_AFFICHAGE);
}

int main(void) {
  if (installer_signaux_main() == -1) {
    return EXIT_FAILURE;
  }

  nettoyer_fifos();
  if (mkfifo(FIFO_MAIN_TRI, 0666) == -1 && errno != EEXIST) {
    perror("mkfifo FIFO_MAIN_TRI");
    return EXIT_FAILURE;
  }
  if (mkfifo(FIFO_TRI_AFFICHAGE, 0666) == -1 && errno != EEXIST) {
    perror("mkfifo FIFO_TRI_AFFICHAGE");
    unlink(FIFO_MAIN_TRI);
    return EXIT_FAILURE;
  }

  pid_t pid_main = getpid();

  /* 1. Lancement du processus Affichage */
  fflush(stdout);
  pid_t pid_affichage = fork();
  if (pid_affichage == -1) {
    perror("fork affichage");
    nettoyer_fifos();
    return EXIT_FAILURE;
  }
  if (pid_affichage == 0) {
    exit(lancer_processus_affichage());
  }

  /* 2. Lancement du processus TRI */
  fflush(stdout);
  pid_t pid_tri = fork();
  if (pid_tri == -1) {
    perror("fork tri");
    kill(pid_affichage, SIGTERM);
    waitpid(pid_affichage, NULL, 0);
    nettoyer_fifos();
    return EXIT_FAILURE;
  }
  if (pid_tri == 0) {
    exit(lancer_processus_tri(pid_main, pid_affichage));
  }

  /* 3. Processus Main (père) : ouvre le FIFO vers TRI et lit stdin */
  int fd_fifo_tri = open(FIFO_MAIN_TRI, O_WRONLY);
  if (fd_fifo_tri == -1) {
    perror("open FIFO_MAIN_TRI (main)");
    kill(pid_tri, SIGTERM);
    kill(pid_affichage, SIGTERM);
    waitpid(pid_tri, NULL, 0);
    waitpid(pid_affichage, NULL, 0);
    nettoyer_fifos();
    return EXIT_FAILURE;
  }

  boucle_commandes_main(fd_fifo_tri);
  close(fd_fifo_tri);

  /* Si Ctrl+C a interrompu main, on prévient TRI pour qu'il s'arrête proprement */
  if (arret_main) {
    kill(pid_tri, SIGTERM);
  }

  waitpid(pid_tri, NULL, 0);
  waitpid(pid_affichage, NULL, 0);

  nettoyer_fifos();
  printf("Fermeture propre du centre de tri.\n");
  return EXIT_SUCCESS;
}
