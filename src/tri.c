#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif

#include "tri.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <unistd.h>

_Static_assert(sizeof(info_zone) <= PIPE_BUF,
               "info_zone doit tenir dans PIPE_BUF pour garantir l'atomicite");
_Static_assert(sizeof(colis) <= PIPE_BUF,
               "colis doit tenir dans PIPE_BUF pour garantir l'atomicite");
_Static_assert(sizeof(etat_centre) <= PIPE_BUF,
               "etat_centre doit tenir dans PIPE_BUF pour garantir l'atomicite");
_Static_assert(TAILLE_LIGNE <= PIPE_BUF,
               "TAILLE_LIGNE doit tenir dans PIPE_BUF pour garantir l'atomicite");

static volatile sig_atomic_t relayer_affichage = 0;
static volatile sig_atomic_t etat_confirme_affichage = 0;
static volatile sig_atomic_t arret_tri = 0;

static void gestionnaire_sigusr1_tri(int sig) {
  (void)sig;
  relayer_affichage = 1;
}

static void gestionnaire_sigusr2_tri(int sig) {
  (void)sig;
  etat_confirme_affichage = 1;
}

static void gestionnaire_arret_tri(int sig) {
  (void)sig;
  arret_tri = 1;
}

static int installer_signaux_tri(void) {
  struct sigaction sa;
  sigemptyset(&sa.sa_mask);
  sa.sa_flags = 0;

  sa.sa_handler = gestionnaire_sigusr1_tri;
  if (sigaction(SIGUSR1, &sa, NULL) == -1) {
    perror("sigaction SIGUSR1 tri");
    return -1;
  }

  sa.sa_handler = gestionnaire_sigusr2_tri;
  if (sigaction(SIGUSR2, &sa, NULL) == -1) {
    perror("sigaction SIGUSR2 tri");
    return -1;
  }

  sa.sa_handler = gestionnaire_arret_tri;
  if (sigaction(SIGTERM, &sa, NULL) == -1) {
    perror("sigaction SIGTERM tri");
    return -1;
  }
  if (sigaction(SIGINT, &sa, NULL) == -1) {
    perror("sigaction SIGINT tri");
    return -1;
  }

  sa.sa_handler = SIG_IGN;
  if (sigaction(SIGPIPE, &sa, NULL) == -1) {
    perror("sigaction SIGPIPE tri");
    return -1;
  }

  return 0;
}

static int ecrire_atomique(int fd, const void *buf, size_t taille) {
  ssize_t n;
  do {
    n = write(fd, buf, taille);
  } while (n == -1 && errno == EINTR);

  if (n != (ssize_t)taille) {
    return -1;
  }
  return 0;
}

static int lire_complet(int fd, void *buf, size_t taille) {
  char *ptr = (char *)buf;
  size_t total_lu = 0;

  while (total_lu < taille) {
    ssize_t n = read(fd, ptr + total_lu, taille - total_lu);
    if (n == 0) {
      return 0;
    }
    if (n == -1) {
      if (errno == EINTR) {
        continue;
      }
      return -1;
    }
    total_lu += (size_t)n;
  }
  return 1;
}

static void fermer_fd(int *fd) {
  if (*fd != -1) {
    close(*fd);
    *fd = -1;
  }
}

char destination_vers_char(destination dest) {
  switch (dest) {
    case ZONE_A:
      return 'A';
    case ZONE_B:
      return 'B';
    case ZONE_C:
      return 'C';
    default:
      return '?';
  }
}

bool char_vers_destination(char c, destination *out_dest) {
  if (out_dest == NULL) {
    return false;
  }
  switch (c) {
    case 'A':
      *out_dest = ZONE_A;
      return true;
    case 'B':
      *out_dest = ZONE_B;
      return true;
    case 'C':
      *out_dest = ZONE_C;
      return true;
    default:
      return false;
  }
}

type_commande analyser_commande(const char *ligne, colis *out_colis) {
  char mot_cmd[32];
  char extra[8];

  if (ligne == NULL) {
    return CMD_INVALIDE;
  }

  if (sscanf(ligne, "%31s", mot_cmd) != 1) {
    return CMD_INVALIDE;
  }

  if (strcmp(mot_cmd, "QUIT") == 0) {
    if (sscanf(ligne, "%31s %7s", mot_cmd, extra) == 1) {
      return CMD_QUIT;
    }
    return CMD_INVALIDE;
  }

  if (strcmp(mot_cmd, "ETAT") == 0) {
    if (sscanf(ligne, "%31s %7s", mot_cmd, extra) == 1) {
      return CMD_ETAT;
    }
    return CMD_INVALIDE;
  }

  if (strcmp(mot_cmd, "COLIS") == 0) {
    char id_buf[TAILLE_ID];
    char dest_buf[8];
    float poids = 0.0f;

    int nb_champs = sscanf(ligne, "%31s %31s %7s %f %7s", mot_cmd, id_buf,
                           dest_buf, &poids, extra);
    if (nb_champs != 4) {
      return CMD_INVALIDE;
    }

    destination dest;
    if (strlen(id_buf) == 0 || strlen(dest_buf) != 1 ||
        !char_vers_destination(dest_buf[0], &dest)) {
      return CMD_INVALIDE;
    }

    if (!isfinite(poids) || poids <= 0.0f) {
      return CMD_INVALIDE;
    }

    if (out_colis != NULL) {
      memset(out_colis, 0, sizeof(*out_colis));
      snprintf(out_colis->id, sizeof(out_colis->id), "%s", id_buf);
      out_colis->dest = dest;
      out_colis->poids = poids;
    }
    return CMD_COLIS;
  }

  return CMD_INVALIDE;
}

void *thread_tri_routage(void *arg) {
  contexte_tri *ctx = (contexte_tri *)arg;
  char ligne[TAILLE_LIGNE];

  while (lire_complet(ctx->pipe_routage[0], ligne, sizeof(ligne)) == 1) {
    colis c;
    memset(&c, 0, sizeof(c));
    if (analyser_commande(ligne, &c) == CMD_COLIS) {
      if (ecrire_atomique(ctx->pipes_zones[c.dest][1], &c, sizeof(c)) == -1) {
        perror("write pipe zone");
        break;
      }
    } else {
      fprintf(stderr,
              "[Tri] Commande invalide : \"%s\" (attendu : COLIS <id> <A|B|C> "
              "<poids>)\n",
              ligne);
    }
  }

  close(ctx->pipe_routage[0]);
  for (int i = 0; i < NB_ZONES; i++) {
    close(ctx->pipes_zones[i][1]);
  }
  return NULL;
}

void *thread_zone(void *arg) {
  arg_zone *az = (arg_zone *)arg;
  contexte_tri *ctx = az->ctx;
  destination zone = az->zone;

  statzone ma_stat;
  memset(&ma_stat, 0, sizeof(ma_stat));
  colis c;

  while (lire_complet(ctx->pipes_zones[zone][0], &c, sizeof(c)) == 1) {
    ma_stat.nb_colis++;
    ma_stat.poids_total += c.poids;

    info_zone info;
    memset(&info, 0, sizeof(info));
    info.est_demande_etat = false;
    info.zone = zone;
    info.dernier_colis = c;
    info.stats = ma_stat;

    if (ecrire_atomique(ctx->pipe_supervision[1], &info, sizeof(info)) == -1) {
      perror("write pipe supervision (zone)");
      break;
    }
  }

  close(ctx->pipes_zones[zone][0]);
  return NULL;
}

static void publier_etat_vers_affichage(contexte_tri *ctx) {
  if (ecrire_atomique(ctx->fd_fifo_affichage, &ctx->etat, sizeof(ctx->etat)) ==
      0) {
    pthread_kill(ctx->th_main, SIGUSR1);
  }
}

void *thread_supervision(void *arg) {
  contexte_tri *ctx = (contexte_tri *)arg;
  info_zone info;

  while (lire_complet(ctx->pipe_supervision[0], &info, sizeof(info)) == 1) {
    if (info.est_demande_etat) {
      ctx->etat.nouveau_colis = false;
      ctx->etat.est_reponse_etat = true;
      publier_etat_vers_affichage(ctx);
      continue;
    }

    if (ctx->etat.objectif_atteint) {
      continue;
    }

    ctx->etat.zones[info.zone] = info.stats;
    ctx->etat.nb_colis_total++;
    ctx->etat.poids_total += info.dernier_colis.poids;
    ctx->etat.a_un_colis = true;
    ctx->etat.dernier_colis = info.dernier_colis;
    ctx->etat.nouveau_colis = true;
    ctx->etat.est_reponse_etat = false;

    if (ctx->etat.nb_colis_total >= OBJECTIF_COLIS) {
      ctx->etat.objectif_atteint = true;
      ctx->etat.fin_simulation = true;
      atomic_store(&ctx->objectif_atteint, 1);
    }

    publier_etat_vers_affichage(ctx);
  }

  if (!ctx->etat.fin_simulation) {
    ctx->etat.fin_simulation = true;
    ctx->etat.nouveau_colis = false;
    ctx->etat.est_reponse_etat = false;
    publier_etat_vers_affichage(ctx);
  }

  close(ctx->pipe_supervision[0]);
  close(ctx->fd_fifo_affichage);
  return NULL;
}

static void demander_etat_supervision(contexte_tri *ctx) {
  info_zone req;
  memset(&req, 0, sizeof(req));
  req.est_demande_etat = true;

  if (ecrire_atomique(ctx->pipe_supervision[1], &req, sizeof(req)) == -1) {
    perror("write pipe supervision (etat)");
  }
}

static void relayer_signaux_tri(const contexte_tri *ctx) {
  if (relayer_affichage) {
    relayer_affichage = 0;
    if (ctx->pid_affichage > 0) {
      kill(ctx->pid_affichage, SIGUSR1);
    }
  }
  if (etat_confirme_affichage) {
    etat_confirme_affichage = 0;
    if (ctx->pid_main > 0) {
      kill(ctx->pid_main, SIGUSR1);
    }
  }
}

enum action_tri {
  ACTION_CONTINUER = 0,
  ACTION_QUITTER
};

static enum action_tri traiter_ligne_main(contexte_tri *ctx,
                                          const char *ligne) {
  type_commande cmd = analyser_commande(ligne, NULL);
  if (cmd == CMD_QUIT) {
    return ACTION_QUITTER;
  }
  if (cmd == CMD_ETAT) {
    demander_etat_supervision(ctx);
    return ACTION_CONTINUER;
  }

  char paquet[TAILLE_LIGNE];
  memset(paquet, 0, sizeof(paquet));
  snprintf(paquet, sizeof(paquet), "%s", ligne);
  if (ecrire_atomique(ctx->pipe_routage[1], paquet, sizeof(paquet)) == -1) {
    perror("write pipe routage");
  }
  return ACTION_CONTINUER;
}

static void fermer_tous_fds_tri(contexte_tri *ctx) {
  fermer_fd(&ctx->fd_fifo_main);
  fermer_fd(&ctx->fd_fifo_affichage);
  fermer_fd(&ctx->pipe_routage[0]);
  fermer_fd(&ctx->pipe_routage[1]);
  fermer_fd(&ctx->pipe_supervision[0]);
  fermer_fd(&ctx->pipe_supervision[1]);
  for (int i = 0; i < NB_ZONES; i++) {
    fermer_fd(&ctx->pipes_zones[i][0]);
    fermer_fd(&ctx->pipes_zones[i][1]);
  }
}

int lancer_processus_tri(pid_t pid_main, pid_t pid_affichage) {
  if (installer_signaux_tri() == -1) {
    return EXIT_FAILURE;
  }

  contexte_tri ctx;
  memset(&ctx, 0, sizeof(ctx));
  ctx.fd_fifo_main = -1;
  ctx.fd_fifo_affichage = -1;
  ctx.pipe_routage[0] = -1;
  ctx.pipe_routage[1] = -1;
  ctx.pipe_supervision[0] = -1;
  ctx.pipe_supervision[1] = -1;
  for (int i = 0; i < NB_ZONES; i++) {
    ctx.pipes_zones[i][0] = -1;
    ctx.pipes_zones[i][1] = -1;
  }
  ctx.pid_main = pid_main;
  ctx.pid_affichage = pid_affichage;
  ctx.th_main = pthread_self();
  ctx.etat.pid_tri = getpid();
  atomic_init(&ctx.objectif_atteint, 0);

  ctx.fd_fifo_main = open(FIFO_MAIN_TRI, O_RDONLY);
  if (ctx.fd_fifo_main == -1) {
    perror("open FIFO_MAIN_TRI (tri)");
    fermer_tous_fds_tri(&ctx);
    return EXIT_FAILURE;
  }

  ctx.fd_fifo_affichage = open(FIFO_TRI_AFFICHAGE, O_WRONLY);
  if (ctx.fd_fifo_affichage == -1) {
    perror("open FIFO_TRI_AFFICHAGE (tri)");
    fermer_tous_fds_tri(&ctx);
    return EXIT_FAILURE;
  }

  int flags = fcntl(ctx.fd_fifo_main, F_GETFL, 0);
  if (flags == -1 ||
      fcntl(ctx.fd_fifo_main, F_SETFL, flags | O_NONBLOCK) == -1) {
    perror("fcntl O_NONBLOCK FIFO_MAIN_TRI");
    fermer_tous_fds_tri(&ctx);
    return EXIT_FAILURE;
  }

  if (ctx.fd_fifo_main >= FD_SETSIZE) {
    fprintf(stderr, "[Tri] Descripteur FIFO hors limites FD_SETSIZE.\n");
    fermer_tous_fds_tri(&ctx);
    return EXIT_FAILURE;
  }

  if (pipe(ctx.pipe_routage) == -1 || pipe(ctx.pipe_supervision) == -1) {
    perror("pipe");
    fermer_tous_fds_tri(&ctx);
    return EXIT_FAILURE;
  }
  for (int i = 0; i < NB_ZONES; i++) {
    if (pipe(ctx.pipes_zones[i]) == -1) {
      perror("pipe zone");
      fermer_tous_fds_tri(&ctx);
      return EXIT_FAILURE;
    }
  }

  /* Bloquer SIGUSR1, SIGUSR2, SIGTERM et SIGINT avant de créer les 5 threads
   * ouvriers : ils héritent de ce masque et ne reçoivent donc jamais ces
   * signaux ; seul Thread Main les débloque atomiquement dans pselect(). */
  sigset_t mask_bloque;
  sigemptyset(&mask_bloque);
  sigaddset(&mask_bloque, SIGUSR1);
  sigaddset(&mask_bloque, SIGUSR2);
  sigaddset(&mask_bloque, SIGTERM);
  sigaddset(&mask_bloque, SIGINT);
  if (pthread_sigmask(SIG_BLOCK, &mask_bloque, NULL) != 0) {
    perror("pthread_sigmask SIG_BLOCK");
    fermer_tous_fds_tri(&ctx);
    return EXIT_FAILURE;
  }

  sigset_t mask_pselect;
  if (pthread_sigmask(SIG_SETMASK, NULL, &mask_pselect) != 0) {
    perror("pthread_sigmask get");
    fermer_tous_fds_tri(&ctx);
    return EXIT_FAILURE;
  }
  sigdelset(&mask_pselect, SIGUSR1);
  sigdelset(&mask_pselect, SIGUSR2);
  sigdelset(&mask_pselect, SIGTERM);
  sigdelset(&mask_pselect, SIGINT);

  bool routage_cree = false;
  int nb_zones_crees = 0;
  bool supervision_cree = false;

  if (pthread_create(&ctx.th_routage, NULL, thread_tri_routage, &ctx) != 0) {
    perror("pthread_create routage");
    goto erreur_threads;
  }
  routage_cree = true;

  arg_zone args_zones[NB_ZONES];
  for (int i = 0; i < NB_ZONES; i++) {
    args_zones[i].ctx = &ctx;
    args_zones[i].zone = (destination)i;
    if (pthread_create(&ctx.th_zones[i], NULL, thread_zone, &args_zones[i]) !=
        0) {
      perror("pthread_create zone");
      goto erreur_threads;
    }
    nb_zones_crees++;
  }

  if (pthread_create(&ctx.th_supervision, NULL, thread_supervision, &ctx) !=
      0) {
    perror("pthread_create supervision");
    goto erreur_threads;
  }
  supervision_cree = true;

  char buf_ligne[TAILLE_LIGNE];
  size_t len_ligne = 0;
  bool ligne_trop_longue = false;
  bool quit_recu = false;
  bool eof_main = false;

  while (!quit_recu && !eof_main) {
    relayer_signaux_tri(&ctx);
    if (arret_tri || atomic_load(&ctx.objectif_atteint)) {
      break;
    }

    fd_set rfds;
    FD_ZERO(&rfds);
    FD_SET(ctx.fd_fifo_main, &rfds);

    int ready =
        pselect(ctx.fd_fifo_main + 1, &rfds, NULL, NULL, NULL, &mask_pselect);

    relayer_signaux_tri(&ctx);
    if (arret_tri || atomic_load(&ctx.objectif_atteint)) {
      break;
    }

    if (ready == -1) {
      if (errno == EINTR) {
        continue;
      }
      perror("pselect FIFO_MAIN_TRI");
      break;
    }

    if (ready > 0 && FD_ISSET(ctx.fd_fifo_main, &rfds)) {
      char chunk[TAILLE_LIGNE];
      for (;;) {
        ssize_t n = read(ctx.fd_fifo_main, chunk, sizeof(chunk));
        if (n > 0) {
          for (ssize_t k = 0; k < n; k++) {
            char c = chunk[k];
            if (c == '\r') {
              continue;
            }
            if (c == '\n') {
              if (ligne_trop_longue) {
                fprintf(stderr, "[Tri] Ligne trop longue, ignoree.\n");
              } else if (len_ligne > 0) {
                buf_ligne[len_ligne] = '\0';
                if (traiter_ligne_main(&ctx, buf_ligne) == ACTION_QUITTER) {
                  quit_recu = true;
                  break;
                }
              }
              len_ligne = 0;
              ligne_trop_longue = false;
            } else if (len_ligne < TAILLE_LIGNE - 1) {
              buf_ligne[len_ligne++] = c;
            } else {
              ligne_trop_longue = true;
            }
          }
          if (quit_recu) {
            break;
          }
        } else if (n == 0) {
          if (!ligne_trop_longue && len_ligne > 0) {
            buf_ligne[len_ligne] = '\0';
            traiter_ligne_main(&ctx, buf_ligne);
          }
          eof_main = true;
          break;
        } else {
          if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) {
            break;
          }
          perror("read FIFO_MAIN_TRI");
          eof_main = true;
          break;
        }
      }
    }
  }

  fermer_fd(&ctx.fd_fifo_main);
  fermer_fd(&ctx.pipe_routage[1]);

  pthread_join(ctx.th_routage, NULL);
  for (int i = 0; i < NB_ZONES; i++) {
    pthread_join(ctx.th_zones[i], NULL);
  }

  fermer_fd(&ctx.pipe_supervision[1]);
  pthread_join(ctx.th_supervision, NULL);

  if (ctx.pid_affichage > 0) {
    kill(ctx.pid_affichage, SIGUSR1);
    kill(ctx.pid_affichage, SIGTERM);
  }

  if (ctx.pid_main > 0) {
    if (atomic_load(&ctx.objectif_atteint)) {
      kill(ctx.pid_main, SIGUSR2);
    } else {
      kill(ctx.pid_main, SIGTERM);
    }
  }

  return EXIT_SUCCESS;

erreur_threads:
  fermer_fd(&ctx.fd_fifo_main);
  fermer_fd(&ctx.pipe_routage[1]);
  if (routage_cree) {
    pthread_join(ctx.th_routage, NULL);
  } else {
    fermer_fd(&ctx.pipe_routage[0]);
    for (int i = 0; i < NB_ZONES; i++) {
      fermer_fd(&ctx.pipes_zones[i][1]);
    }
  }
  for (int i = 0; i < nb_zones_crees; i++) {
    pthread_join(ctx.th_zones[i], NULL);
  }
  for (int i = nb_zones_crees; i < NB_ZONES; i++) {
    fermer_fd(&ctx.pipes_zones[i][0]);
  }
  fermer_fd(&ctx.pipe_supervision[1]);
  if (supervision_cree) {
    pthread_join(ctx.th_supervision, NULL);
  } else {
    fermer_fd(&ctx.pipe_supervision[0]);
    fermer_fd(&ctx.fd_fifo_affichage);
  }
  return EXIT_FAILURE;
}
