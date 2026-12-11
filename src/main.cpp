#include <Arduino.h>            // fonctions de base (Serial, millis, digitalRead...)
#include <ESP32Servo.h>         // pilotage du servomoteur
#include <WiFi.h>               // connexion Wi-Fi
#include <WiFiClientSecure.h>   // liaison chiffree TLS
#include <PubSubClient.h>       // client MQTT
#include <ArduinoJson.h>        // lecture et ecriture du JSON
#include <BluetoothSerial.h>    // Bluetooth Classic (profil SPP)
#include <BLEDevice.h>          // BLE : initialisation et diffusion
#include <BLEServer.h>          // BLE : serveur GATT
#include <BLEUtils.h>           // BLE : outils (UUID)
#include <BLE2902.h>            // BLE : descripteur qui autorise les notifications
#include <time.h>               // heure (NTP, time, mktime)
#include "esp_random.h"         // generateur aleatoire de la puce (nonce)
#include "mbedtls/md.h"         // calcul HMAC-SHA256
#include "secrets.h"            // WIFI_SSID, WIFI_PASS, CA_CERT, CLE_SIGNATURE, UTILISATEURS_LOCAUX

// ===== Gestion des droits en MQTT =====
#define EXIGER_SIGNATURE 1      // 1 = seules les commandes signees par le service passent
#define AGE_MAX_S 30            // une commande de plus de 30 s est refusee
#define NB_IDS 8                // nombre de request_id gardes en memoire (anti rejeu)

// ===== Autorisation locale en Bluetooth =====
#define LONGUEUR_PREUVE 32      // on garde les 32 premiers caracteres du HMAC (128 bits)
#define ECHECS_MAX 3            // apres 3 preuves fausses...
#define BLOCAGE_MS 30000        // ...plus aucune tentative pendant 30 s

// ===== Broches =====
#define PIN_IR_ENTREE 32        // capteur IR1, devant la barriere
#define PIN_IR_SORTIE 33        // capteur IR2, apres la barriere
#define SERVO_PIN 13            // signal du servomoteur

// ===== Servo =====
#define ANGLE_OUVERT 90         // angle barriere ouverte
#define ANGLE_FERME 179         // angle barriere fermee
#define DUREE_MOUVEMENT_MS 700  // temps que met le servo pour ouvrir ou fermer

// ===== Reseau =====
#define UTILISER_TLS 1                          // 0 = en clair (1883)   1 = chiffre TLS (8883)
#define DELAI_WIFI_MS  10000                    // au demarrage, on n'attend pas le Wi-Fi plus de 10 s
#define DELAI_HEURE_MS 10000                    // ni l'heure plus de 10 s
#define PAUSE_MQTT_MS   5000                    // temps entre deux essais de connexion au broker
const char* MQTT_HOST = "broker.hivemq.com";    // broker public
#if UTILISER_TLS
  const uint16_t MQTT_PORT = 8883;              // port MQTT chiffre
  WiFiClientSecure tcp;                         // liaison chiffree
#else
  const uint16_t MQTT_PORT = 1883;              // port MQTT en clair
  WiFiClient tcp;                               // liaison en clair
#endif
PubSubClient mqtt(tcp);                         // client MQTT pose sur la liaison

// ===== Topics (G2 = notre binome) =====
const char* TOPIC_CMD     = "PARK/G2/CMD";      // on recoit les commandes ici
const char* TOPIC_ACK     = "PARK/G2/ACK";      // on repond OK ou REFUS
const char* TOPIC_STATE   = "PARK/G2/STATE";    // on annonce l'etat de la barriere
const char* TOPIC_STATUS  = "PARK/G2/STATUS";   // on signale les evenements et les defauts
const char* TOPIC_SENSORS = "PARK/G2/SENSORS";  // etat des deux capteurs IR

// ===== Bluetooth =====
#define NOM_BLUETOOTH "Park_G2"                                 // nom visible sur le telephone
#define UUID_SERVICE "6E400001-B5A3-F393-E0A9-E50E24DCCA9E"     // service Nordic UART
#define UUID_RX      "6E400002-B5A3-F393-E0A9-E50E24DCCA9E"     // telephone -> ESP32 (Write)
#define UUID_TX      "6E400003-B5A3-F393-E0A9-E50E24DCCA9E"     // ESP32 -> telephone (Notify)

// ===== Delais du cycle de passage =====
#define DELAI_LIBRE_MS   1500   // voie libre pendant 1,5 s avant de fermer
#define DELAI_ABANDON_MS 20000  // si personne ne passe en 20 s, on referme
#define DELAI_BLOCAGE_MS 30000  // faisceau coupe plus de 30 s : capteur bloque

// ===== Variables de la barriere =====
Servo myServo;                        // le servomoteur de la barriere
String etatBarriere = "FERMEE";       // position : OUVERTE ou FERMEE
String etatCycle = "FERMEE";          // FERMEE, OUVERTURE, OUVERTE, ATTENTE_PASSAGE, FERMETURE, DEFAUT
String requestIdPassage = "";         // commande qui a ouvert la barriere
String raisonDefaut = "";             // pourquoi on est en defaut
unsigned long debutPassage = 0;       // moment de l'ouverture
unsigned long debutPresence = 0;      // depuis quand un faisceau est coupe
unsigned long debutVoieLibre = 0;     // depuis quand les deux faisceaux sont libres
bool ancienIn = false;                // derniere valeur envoyee pour IR1
bool ancienOut = false;               // derniere valeur envoyee pour IR2
bool cycleAutorise = false;           // une commande valide a autorise UN passage
bool passageIR2Vu = false;            // la voiture autorisee a ete vue par IR2
bool ir1Liberee = false;              // la voiture autorisee a quitte IR1
bool secondVehiculeSignale = false;   // passage supplementaire deja signale
bool doublePresenceSignalee = false;  // double presence deja signalee

// ===== Variables MQTT =====
unsigned long dernierEssai = 0;       // date du dernier essai de connexion MQTT
String idsRecents[NB_IDS];            // derniers request_id executes
int indexIds = 0;                     // prochaine case a remplir

// ===== Variables Bluetooth =====
enum Canal { CANAL_MQTT, CANAL_CLASSIC, CANAL_BLE };   // d'ou vient une commande
BluetoothSerial SerialBT;                              // liaison serie Bluetooth Classic
BLEServer* serveurBLE = nullptr;                       // serveur GATT
BLECharacteristic* caracTX = nullptr;                  // caracteristique de reponse (Notify)
bool bleConnecte = false;                              // un telephone est connecte en BLE
bool classicConnecte = false;                          // un telephone est connecte en Classic
bool relancerDiffusion = false;                        // a faire apres une deconnexion BLE
String commandeBLE = "";                               // commande BLE en attente
volatile bool commandeBLEArrivee = false;              // vrai quand une commande BLE attend
String nonceCourant = "";                              // defi en cours, vide = aucun
Canal canalDuNonce = CANAL_CLASSIC;                    // liaison qui a demande le defi
int echecsPreuve = 0;                                  // nombre de preuves fausses de suite
unsigned long finBlocage = 0;                          // fin du blocage apres trop d'echecs

// ===== Utilisateurs autorises hors ligne =====
struct UtilisateurLocal {
  const char* id;        // identifiant, par exemple u17
  const char* cleHex;    // SHA-256 du code, 64 caracteres hexa
};
const UtilisateurLocal utilisateursLocaux[] = UTILISATEURS_LOCAUX;                                // liste de secrets.h
const int NB_UTILISATEURS = sizeof(utilisateursLocaux) / sizeof(utilisateursLocaux[0]);           // taille de la liste

// ===== Capteurs =====
bool presenceVoitureIn() {
  return digitalRead(PIN_IR_ENTREE) == 0;   // 0 = faisceau coupe = voiture presente
}

bool presenceVoitureOut() {
  return digitalRead(PIN_IR_SORTIE) == 0;   // 0 = faisceau coupe = voiture presente
}

// ===== Outils de signature (HMAC-SHA256) =====
bool hexVersOctets(const char* hex, unsigned char* sortie, size_t taille) {
  if (strlen(hex) != taille * 2) {                    // 2 caracteres hexa par octet
    return false;                                     // mauvaise longueur
  }
  for (size_t i = 0; i < taille; i++) {               // pour chaque octet
    unsigned int valeur;                              // valeur lue
    if (sscanf(hex + 2 * i, "%2x", &valeur) != 1) {   // lecture de 2 caracteres hexa
      return false;                                   // caractere invalide
    }
    sortie[i] = (unsigned char)valeur;                // rangement de l'octet
  }
  return true;                                        // conversion reussie
}

String hmacHex(const char* cleHex, String texte) {
  unsigned char cle[32];                                                               // cle en octets
  if (!hexVersOctets(cleHex, cle, 32)) {                                               // cle hexa -> octets
    return "";                                                                         // cle mal ecrite
  }
  unsigned char resultat[32];                                                          // HMAC en octets
  const mbedtls_md_info_t* sha256 = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);      // choix de SHA-256
  if (mbedtls_md_hmac(sha256, cle, 32, (const unsigned char*)texte.c_str(), texte.length(), resultat) != 0) {   // calcul du HMAC
    return "";                                                                         // calcul echoue
  }
  char hex[65];                                                                        // 64 caracteres + fin de chaine
  for (int i = 0; i < 32; i++) {                                                       // pour chaque octet
    sprintf(hex + 2 * i, "%02x", resultat[i]);                                         // octet -> 2 caracteres hexa
  }
  return String(hex);                                                                  // HMAC en hexa
}

bool signaturesEgales(String a, String b) {
  if (a.length() != b.length()) {                  // longueurs differentes
    return false;                                  // signatures differentes
  }
  unsigned char difference = 0;                    // cumul des ecarts
  for (unsigned int i = 0; i < a.length(); i++) {  // on parcourt TOUS les caracteres
    difference |= a[i] ^ b[i];                     // un ecart laisse une trace
  }
  return difference == 0;                          // egales si aucun ecart
}

time_t lireDateISO(String texte) {
  int annee, mois, jour, heure, minute, seconde;   // champs de la date
  if (sscanf(texte.c_str(), "%d-%d-%dT%d:%d:%dZ", &annee, &mois, &jour, &heure, &minute, &seconde) != 6) {   // format 2026-12-04T12:55:00Z
    return 0;                                      // format faux
  }
  struct tm t = {};                                // structure de date vide
  t.tm_year = annee - 1900;                        // annees depuis 1900
  t.tm_mon = mois - 1;                             // mois de 0 a 11
  t.tm_mday = jour;                                // jour du mois
  t.tm_hour = heure;                               // heure
  t.tm_min = minute;                               // minute
  t.tm_sec = seconde;                              // seconde
  return mktime(&t);                               // secondes depuis 1970 (ESP32 en UTC)
}

bool dejaTraite(String requestId) {
  for (int i = 0; i < NB_IDS; i++) {        // on parcourt la memoire
    if (idsRecents[i] == requestId) {       // identifiant deja vu
      return true;                          // c'est un rejeu
    }
  }
  return false;                             // identifiant nouveau
}

void memoriserId(String requestId) {
  idsRecents[indexIds] = requestId;         // on range l'identifiant
  indexIds = (indexIds + 1) % NB_IDS;       // case suivante, retour au debut apres la derniere
}

// ===== Messages MQTT envoyes (sans reseau, publish echoue sans bloquer) =====
void envoyerAck(String requestId, String statut, String raison) {
  JsonDocument doc;                         // document JSON vide
  doc["request_id"] = requestId;            // commande concernee
  doc["status"] = statut;                   // OK ou REFUS
  doc["reason"] = raison;                   // motif
  String texte;                             // texte a publier
  serializeJson(doc, texte);                // JSON -> texte
  mqtt.publish(TOPIC_ACK, texte.c_str());   // envoi sur le topic ACK
  Serial.print("ACK : ");                   // trace sur le moniteur serie
  Serial.println(texte);                    // contenu de l'ACK
}

void envoyerEtat(String requestId) {
  JsonDocument doc;                           // document JSON vide
  doc["state"] = etatBarriere;                // position de la barriere
  doc["cycle"] = etatCycle;                   // etape du cycle de passage
  doc["passage"] = passageIR2Vu;              // vrai si la voiture a ete vue a la sortie
  doc["request_id"] = requestId;              // commande qui a donne cet etat
  String texte;                               // texte a publier
  serializeJson(doc, texte);                  // JSON -> texte
  mqtt.publish(TOPIC_STATE, texte.c_str());   // envoi sur le topic STATE
  Serial.print("Etat : ");                    // trace sur le moniteur serie
  Serial.println(texte);                      // contenu de l'etat
}

void envoyerEvenement(String nom) {
  JsonDocument doc;                            // document JSON vide
  doc["status"] = "ONLINE";                    // la carte est en ligne
  doc["fault"] = nom;                          // nom de l'evenement ou du defaut
  doc["request_id"] = requestIdPassage;        // cycle concerne
  String texte;                                // texte a publier
  serializeJson(doc, texte);                   // JSON -> texte
  mqtt.publish(TOPIC_STATUS, texte.c_str());   // envoi sur le topic STATUS
  Serial.print("EVENEMENT : ");                // trace sur le moniteur serie
  Serial.println(texte);                       // contenu de l'evenement
}

void envoyerCapteurs() {
  JsonDocument doc;                                   // document JSON vide
  doc["ir_entree"] = ancienIn;                        // true = faisceau d'entree coupe
  doc["ir_sortie"] = ancienOut;                       // true = faisceau de sortie coupe
  String texte;                                       // texte a publier
  serializeJson(doc, texte);                          // JSON -> texte
  mqtt.publish(TOPIC_SENSORS, texte.c_str(), true);   // true = message conserve par le broker
}

void surveillerCapteurs() {
  bool in = presenceVoitureIn();               // lecture de IR1
  bool out = presenceVoitureOut();             // lecture de IR2
  if (in != ancienIn || out != ancienOut) {    // on ne publie que si un capteur a change
    ancienIn = in;                             // on memorise la nouvelle valeur de IR1
    ancienOut = out;                           // on memorise la nouvelle valeur de IR2
    Serial.print("Capteurs : IR entree = ");   // trace sur le moniteur serie
    Serial.print(in);                          // valeur de IR1
    Serial.print("   IR sortie = ");           // suite de la trace
    Serial.println(out);                       // valeur de IR2
    envoyerCapteurs();                         // publication sur SENSORS
  }
}

// ===== Mouvements de la barriere =====
void ouvrirBarriere() {
  myServo.write(ANGLE_OUVERT);   // consigne d'ouverture
  delay(DUREE_MOUVEMENT_MS);     // on laisse le servo arriver
  etatBarriere = "OUVERTE";      // c'est la consigne, pas une mesure
}

bool fermerSousSurveillance() {
  etatCycle = "FERMETURE";                                 // on entre dans l'etape fermeture
  myServo.write(ANGLE_FERME);                              // consigne de fermeture
  unsigned long debut = millis();                          // debut de la descente
  while (millis() - debut < DUREE_MOUVEMENT_MS) {          // pendant toute la descente
    if (presenceVoitureIn() || presenceVoitureOut()) {     // R4 : une presence apparait
      myServo.write(ANGLE_OUVERT);                         // on remonte tout de suite
      delay(DUREE_MOUVEMENT_MS);                           // on laisse le servo arriver
      etatBarriere = "OUVERTE";                            // la barriere est rouverte
      etatCycle = "OUVERTE";                               // on retentera quand la voie sera libre
      debutPresence = 0;                                   // remise a zero du chrono de presence
      debutVoieLibre = 0;                                  // remise a zero du chrono de voie libre
      envoyerEvenement("DETECTION_PENDANT_FERMETURE");     // on signale l'anomalie
      envoyerEtat(requestIdPassage);                       // on publie l'etat reel
      return false;                                        // la fermeture a echoue
    }
    delay(10);                                             // petite pause entre deux lectures
  }
  etatBarriere = "FERMEE";                                 // la barriere est fermee
  etatCycle = "FERMEE";                                    // le cycle est termine
  cycleAutorise = false;                                   // l'autorisation est consommee
  envoyerEtat(requestIdPassage);                           // on publie l'etat reel
  return true;                                             // la fermeture a reussi
}

// ===== Cycle de passage et petit train (regles R1 a R5) =====
void declarerDefaut(String raison) {
  etatCycle = "DEFAUT";            // plus aucune ouverture n'est acceptee
  raisonDefaut = raison;           // on garde le motif
  cycleAutorise = false;           // l'autorisation est annulee
  envoyerEvenement(raison);        // on signale le defaut
  envoyerEtat(requestIdPassage);   // on publie l'etat
}

void demarrerCycle(String requestId) {
  requestIdPassage = requestId;     // on retient la commande qui ouvre
  cycleAutorise = true;             // R1 : une autorisation = un passage
  passageIR2Vu = false;             // la voiture n'a pas encore ete vue par IR2
  ir1Liberee = false;               // la voiture est encore devant IR1
  secondVehiculeSignale = false;    // rien signale pour ce cycle
  doublePresenceSignalee = false;   // rien signale pour ce cycle
  debutPresence = 0;                // remise a zero du chrono de presence
  debutVoieLibre = 0;               // remise a zero du chrono de voie libre
  etatCycle = "OUVERTURE";          // etape ouverture
  ouvrirBarriere();                 // mouvement du servo
  etatCycle = "ATTENTE_PASSAGE";    // R2 : on attend la confirmation par IR2
  debutPassage = millis();          // debut de l'attente
}

void gererCycle() {
  if (etatCycle != "ATTENTE_PASSAGE" && etatCycle != "OUVERTE") {    // on ne surveille que barriere ouverte
    return;                                                          // rien a faire
  }
  bool ir1 = presenceVoitureIn();                                    // lecture de IR1
  bool ir2 = presenceVoitureOut();                                   // lecture de IR2

  if (ir1 || ir2) {                                                  // un faisceau est coupe
    debutVoieLibre = 0;                                              // la voie n'est plus libre
    if (debutPresence == 0) {                                        // debut d'une presence
      debutPresence = millis();                                      // on lance le chrono
    }
    if (millis() - debutPresence > DELAI_BLOCAGE_MS) {               // R5 : coupe depuis trop longtemps
      declarerDefaut("CAPTEUR_BLOQUE");                              // passage en defaut
      return;                                                        // on sort
    }
  } else {                                                           // les deux faisceaux sont libres
    debutPresence = 0;                                               // plus de presence
    if (debutVoieLibre == 0) {                                       // debut de la voie libre
      debutVoieLibre = millis();                                     // on lance le chrono
    }
  }

  if (etatCycle == "ATTENTE_PASSAGE") {                              // suivi de la voiture autorisee
    if (!ir1 && !ir1Liberee) {                                       // elle vient de quitter IR1
      ir1Liberee = true;                                             // on le memorise
      Serial.println("IR1 libere par la voiture autorisee");         // trace
    }
    if (ir2 && !passageIR2Vu) {                                      // elle arrive sur IR2
      passageIR2Vu = true;                                           // passage constate
      Serial.println("Passage constate : voiture vue par IR2");      // trace
    }
    if (ir1 && ir2 && !doublePresenceSignalee) {                     // IR1 et IR2 coupes : ambigu
      doublePresenceSignalee = true;                                 // on ne le signale qu'une fois
      envoyerEvenement("DOUBLE_PRESENCE");                           // on signale sans conclure
    }
    if (ir1Liberee && ir1 && !secondVehiculeSignale) {               // IR1 recoupe : autre vehicule
      secondVehiculeSignale = true;                                  // on ne le signale qu'une fois
      envoyerEvenement("PASSAGE_SUPPLEMENTAIRE");                    // petit train possible
    }
  }

  if (ir1 || ir2) {                                                  // R4 : jamais de fermeture sur une presence
    return;                                                          // on attend
  }
  unsigned long libreDepuis = millis() - debutVoieLibre;             // duree de la voie libre

  if (etatCycle == "ATTENTE_PASSAGE") {                              // cycle normal
    if (passageIR2Vu && libreDepuis > DELAI_LIBRE_MS) {              // R3 : IR2 vu puis voie libre
      Serial.println("Passage termine, fermeture");                  // trace
      fermerSousSurveillance();                                      // fermeture surveillee
    } else if (!passageIR2Vu && millis() - debutPassage > DELAI_ABANDON_MS) {   // personne n'est passe
      Serial.println("Aucun passage, fermeture");                    // trace
      fermerSousSurveillance();                                      // fermeture surveillee
    }
  } else {                                                           // etat OUVERTE apres une reouverture
    if (libreDepuis > DELAI_LIBRE_MS) {                              // la voie est libre depuis 1,5 s
      Serial.println("Voie libre, nouvelle tentative de fermeture"); // trace
      fermerSousSurveillance();                                      // on retente
    }
  }
}

// ===== Traitement commun aux trois entrees (MQTT, Classic, BLE) =====
String controlerAction(String action) {
  bool voitureIn  = presenceVoitureIn();                   // lecture de IR1, une seule fois
  bool voitureOut = presenceVoitureOut();                  // lecture de IR2, une seule fois
  if (action == "OUVRIR") {                                // controles de l'ouverture
    if (etatCycle == "DEFAUT") {                           // systeme en defaut
      return "SYSTEME_EN_DEFAUT";                          // refus
    }
    if (etatCycle != "FERMEE") {                           // un cycle est deja en cours
      return "CYCLE_EN_COURS";                             // refus
    }
    if (!voitureIn) {                                      // pas de voiture devant IR1
      return "VOITURE_ABSENTE";                            // refus
    }
  }
  if (action == "FERMER" && (voitureIn || voitureOut)) {   // un faisceau est coupe
    return "ATTENTE_PASSAGE";                              // refus
  }
  return "";                                               // chaine vide = action permise
}

String lancerAction(String action, String requestId) {
  if (action == "OUVRIR") {             // ouverture
    demarrerCycle(requestId);           // gererCycle() refermera
    envoyerEtat(requestId);             // etat apres ouverture
    return "OPENED";                    // etat reel obtenu
  }
  requestIdPassage = requestId;         // fermeture manuelle : commande concernee
  cycleAutorise = false;                // plus d'autorisation en cours
  raisonDefaut = "";                    // sert aussi a sortir d'un defaut
  if (fermerSousSurveillance()) {       // fermeture surveillee, publie l'etat elle-meme
    return "CLOSED";                    // la barriere est fermee
  }
  return "ERROR:SAFETY";                // une presence a interrompu la fermeture
}

// ===== Entree MQTT : commande JSON signee par le service des droits =====
void reception(char* topic, byte* payload, unsigned int length) {
  if (String(topic) != TOPIC_CMD) {                                      // on ne traite que les commandes
    return;                                                              // autre topic : on ignore
  }
  Serial.print("Commande MQTT : ");                                      // trace
  Serial.write(payload, length);                                         // contenu brut
  Serial.println();                                                      // fin de ligne

  JsonDocument doc;                                                      // document JSON vide
  DeserializationError erreur = deserializeJson(doc, payload, length);   // texte -> JSON
  if (erreur) {                                                          // ce n'est pas du JSON
    envoyerAck("", "REFUS", "JSON_INVALIDE");                            // refus
    return;                                                              // on arrete
  }

  String requestId = doc["request_id"] | "";                             // identifiant de la commande
  String action    = doc["action"]     | "";                             // OUVRIR, FERMER ou LIRE_ETAT
  String userId    = doc["user_id"]    | "";                             // utilisateur
  String issuedAt  = doc["issued_at"]  | "";                             // date d'emission
  if (requestId == "" || action == "" || userId == "" || issuedAt == "") {   // un champ manque
    envoyerAck(requestId, "REFUS", "CHAMP_MANQUANT");                    // refus
    return;                                                              // on arrete
  }

  if (dejaTraite(requestId)) {                                           // commande deja executee
    envoyerAck(requestId, "REFUS", "DEJA_TRAITEE");                      // refus du rejeu
    return;                                                              // on arrete
  }

  if (action != "OUVRIR" && action != "FERMER" && action != "LIRE_ETAT") {   // action inconnue
    envoyerAck(requestId, "REFUS", "ACTION_INCONNUE");                   // refus
    return;                                                              // on arrete
  }

  if (action == "LIRE_ETAT") {                                           // simple lecture, rien ne bouge
    envoyerAck(requestId, "OK", "COMMANDE_ACCEPTEE");                    // accuse
    envoyerEtat(requestId);                                              // etat actuel
    return;                                                              // termine
  }

#if EXIGER_SIGNATURE
  String signatureRecue = doc["sig"] | "";                                                                        // signature du message
  String signatureAttendue = hmacHex(CLE_SIGNATURE, requestId + "|" + action + "|" + userId + "|" + issuedAt);    // signature recalculee
  if (signatureRecue == "" || signatureAttendue == "" || !signaturesEgales(signatureRecue, signatureAttendue)) {  // absente ou fausse
    envoyerAck(requestId, "REFUS", "SIGNATURE_INVALIDE");                // refus
    return;                                                              // on arrete
  }
  time_t heureActuelle = time(nullptr);                                  // heure de l'ESP32
  time_t heureEmission = lireDateISO(issuedAt);                          // heure d'emission
  if (heureActuelle < 1700000000) {                                      // horloge pas encore reglee
    envoyerAck(requestId, "REFUS", "HORLOGE_NON_REGLEE");                // refus
    return;                                                              // on arrete
  }
  if (heureEmission == 0 || labs((long)(heureActuelle - heureEmission)) > AGE_MAX_S) {   // date fausse ou trop ancienne
    envoyerAck(requestId, "REFUS", "COMMANDE_EXPIREE");                  // refus
    return;                                                              // on arrete
  }
#endif

  String refus = controlerAction(action);                                // securites communes aux trois entrees
  if (refus != "") {                                                     // une securite s'y oppose
    envoyerAck(requestId, "REFUS", refus);                               // refus avec le motif
    return;                                                              // on arrete
  }

  memoriserId(requestId);                                                // on retient la commande
  envoyerAck(requestId, "OK", "COMMANDE_ACCEPTEE");                      // un seul ACK
  lancerAction(action, requestId);                                       // mouvement et etat reel
}

void connexionMQTT() {
  String clientId = "ESP32-G2-" + String((uint32_t)ESP.getEfuseMac(), HEX);   // identifiant unique (adresse MAC)
  if (mqtt.connect(clientId.c_str())) {         // tentative de connexion
    Serial.print("MQTT connecte sur le port "); // trace
    Serial.println(MQTT_PORT);                  // port utilise
    mqtt.subscribe(TOPIC_CMD);                  // on ecoute les commandes
    envoyerEtat("reconnexion");                 // etat reel annonce, sans rien bouger
    envoyerCapteurs();                          // valeurs actuelles des capteurs
  } else {                                      // echec
    Serial.print("Echec MQTT, code ");          // trace
    Serial.println(mqtt.state());               // code d'erreur PubSubClient
#if UTILISER_TLS
    char detail[100];                           // texte de l'erreur TLS
    tcp.lastError(detail, sizeof(detail));      // certificat refuse, heure fausse...
    Serial.print("Erreur TLS : ");              // trace
    Serial.println(detail);                     // detail
#endif
  }
}

// ===== Entree Bluetooth : reponses et preuve =====
void repondre(Canal canal, String texte) {
  if (canal == CANAL_CLASSIC) {                  // reponse en Bluetooth Classic
    SerialBT.println(texte);                     // envoi d'une ligne
    Serial.println("[Classic] -> " + texte);     // trace
  } else if (canal == CANAL_BLE) {               // reponse en BLE
    if (bleConnecte) {                           // seulement si un telephone est la
      caracTX->setValue(texte);                  // valeur de la caracteristique TX
      caracTX->notify();                         // notification vers le telephone
    }
    Serial.println("[BLE] -> " + texte);         // trace
  }
}

String nouveauNonce() {
  char texte[13];                                                                                                   // 12 caracteres + fin de chaine
  snprintf(texte, sizeof(texte), "%08x%04x", (unsigned int)esp_random(), (unsigned int)(esp_random() & 0xFFFF));    // 48 bits aleatoires en hexa
  return String(texte);                                                                                             // le defi
}

bool preuveValide(String commande, String utilisateur, String preuve, Canal canal) {
  if (millis() < finBlocage) {                                           // trop d'echecs recents
    Serial.println("Tentatives bloquees temporairement");                // trace
    return false;                                                        // refus
  }
  if (nonceCourant == "" || canalDuNonce != canal) {                     // pas de defi, ou demande sur une autre liaison
    return false;                                                        // refus
  }
  String nonce = nonceCourant;                                           // on prend le defi
  nonceCourant = "";                                                     // il ne sert qu'une fois, reussite ou echec

  bool valide = false;                                                   // resultat
  for (int i = 0; i < NB_UTILISATEURS; i++) {                            // on cherche l'utilisateur
    if (utilisateur == utilisateursLocaux[i].id) {                       // utilisateur connu
      String attendue = hmacHex(utilisateursLocaux[i].cleHex, nonce + "|" + commande + "|" + utilisateur);   // preuve attendue
      if (attendue != "") {                                              // calcul reussi
        attendue = attendue.substring(0, LONGUEUR_PREUVE);               // on garde 32 caracteres
        valide = signaturesEgales(preuve, attendue);                     // comparaison a temps constant
      }
    }
  }

  if (valide) {                                                          // bonne preuve
    echecsPreuve = 0;                                                    // on remet le compteur a zero
  } else {                                                               // mauvaise preuve
    echecsPreuve = echecsPreuve + 1;                                     // un echec de plus
    if (echecsPreuve >= ECHECS_MAX) {                                    // 3 echecs de suite
      echecsPreuve = 0;                                                  // on repart de zero
      finBlocage = millis() + BLOCAGE_MS;                                // blocage de 30 s
      envoyerEvenement("TENTATIVES_BLUETOOTH_REFUSEES");                 // on le signale si le reseau est la
    }
  }
  return valide;                                                         // vrai si l'utilisateur est autorise
}

String codeBluetooth(String raison) {
  if (raison == "VOITURE_ABSENTE")   return "ERROR:NO_VEHICLE";   // pas de voiture devant IR1
  if (raison == "ATTENTE_PASSAGE")   return "ERROR:SAFETY";       // un faisceau est coupe
  if (raison == "CYCLE_EN_COURS")    return "ERROR:BUSY";         // un cycle est en cours
  if (raison == "SYSTEME_EN_DEFAUT") return "ERROR:FAULT";        // systeme en defaut
  return "DENIED";                                                // autre refus
}

// ===== Entree Bluetooth : traitement d'une ligne (Classic et BLE) =====
void traiterCommande(String ligne, Canal canal) {
  ligne.trim();                                                // on enleve espaces et fin de ligne
  if (ligne.length() == 0) {                                   // ligne vide
    return;                                                    // rien a faire
  }
  Serial.println(String(canal == CANAL_BLE ? "[BLE]" : "[Classic]") + " recu : " + ligne);   // trace

  String commande = ligne;                                     // par defaut, toute la ligne
  String utilisateur = "";                                     // deuxieme mot
  String preuve = "";                                          // troisieme mot
  int espace1 = ligne.indexOf(' ');                            // premier espace
  if (espace1 > 0) {                                           // il y a plusieurs mots
    commande = ligne.substring(0, espace1);                    // premier mot
    String reste = ligne.substring(espace1 + 1);               // le reste
    reste.trim();                                              // nettoyage
    int espace2 = reste.indexOf(' ');                          // deuxieme espace
    if (espace2 > 0) {                                         // il y a une preuve
      utilisateur = reste.substring(0, espace2);               // deuxieme mot
      preuve = reste.substring(espace2 + 1);                   // troisieme mot
      preuve.trim();                                           // nettoyage
      preuve.toLowerCase();                                    // hexa en minuscules
    } else {                                                   // pas de preuve
      utilisateur = reste;                                     // seulement l'utilisateur
    }
  }
  commande.toUpperCase();                                      // open et OPEN sont acceptes

  if (commande == "PING") {                                    // test de la liaison
    repondre(canal, "PONG");                                   // reponse
    return;                                                    // termine
  }
  if (commande == "STATUS") {                                  // lecture de l'etat, sans preuve
    if (etatCycle == "DEFAUT") {                               // systeme en defaut
      repondre(canal, "ERROR:FAULT");                          // reponse
    } else if (etatBarriere == "OUVERTE") {                    // barriere ouverte
      repondre(canal, "OPENED");                               // reponse
    } else {                                                   // barriere fermee
      repondre(canal, "CLOSED");                               // reponse
    }
    return;                                                    // termine
  }
  if (commande == "HELLO") {                                   // demande d'un defi
    nonceCourant = nouveauNonce();                             // nouveau defi
    canalDuNonce = canal;                                      // valable sur cette liaison seulement
    repondre(canal, "NONCE:" + nonceCourant);                  // envoi du defi
    return;                                                    // termine
  }

  if (commande != "OPEN" && commande != "CLOSE") {             // commande inconnue
    repondre(canal, "DENIED");                                 // refus
    return;                                                    // on arrete
  }
  if (!preuveValide(commande, utilisateur, preuve, canal)) {   // l'utilisateur n'est pas autorise
    repondre(canal, "DENIED");                                 // refus sans detail
    return;                                                    // on arrete
  }

  String action = (commande == "OPEN") ? "OUVRIR" : "FERMER";  // meme vocabulaire qu'en MQTT
  String refus = controlerAction(action);                      // memes securites qu'en MQTT
  if (refus != "") {                                           // une securite s'y oppose
    repondre(canal, codeBluetooth(refus));                     // refus avec le code Bluetooth
    return;                                                    // on arrete
  }

  String requestId = "bt-" + utilisateur + "-" + String(millis());   // identifiant de la commande Bluetooth
  String resultat = lancerAction(action, requestId);                 // mouvement
  repondre(canal, resultat);                                         // etat reel obtenu
}

// ===== Entree Bluetooth : evenements BLE =====
class EvenementsServeur : public BLEServerCallbacks {
  void onConnect(BLEServer* s) {
    bleConnecte = true;                             // un telephone est connecte
    Serial.println("[BLE] telephone connecte");     // trace
  }
  void onDisconnect(BLEServer* s) {
    bleConnecte = false;                            // plus de telephone
    relancerDiffusion = true;                       // loop() relancera la diffusion
    Serial.println("[BLE] telephone deconnecte");   // trace, la barriere ne bouge pas
  }
};

class EvenementsEcriture : public BLECharacteristicCallbacks {
  void onWrite(BLECharacteristic* caracteristique) {
    String valeur = caracteristique->getValue();          // texte ecrit par le telephone
    if (valeur.length() > 0 && !commandeBLEArrivee) {     // pas de commande deja en attente
      commandeBLE = valeur;                               // on la range
      commandeBLEArrivee = true;                          // loop() la traitera
    }
  }
};

// ===== Entree Bluetooth : demarrage et lecture =====
void demarrerBluetooth() {
  BLEDevice::init(NOM_BLUETOOTH);                                 // demarrage du BLE avec notre nom
  BLEDevice::setMTU(185);                                         // la preuve tient dans un seul message
  serveurBLE = BLEDevice::createServer();                         // l'ESP32 est le serveur GATT
  serveurBLE->setCallbacks(new EvenementsServeur());              // connexion et deconnexion
  BLEService* service = serveurBLE->createService(UUID_SERVICE);  // service Nordic UART
  caracTX = service->createCharacteristic(UUID_TX, BLECharacteristic::PROPERTY_NOTIFY);                     // reponses (Notify)
  caracTX->addDescriptor(new BLE2902());                                                                   // le telephone active les notifications
  BLECharacteristic* caracRX = service->createCharacteristic(UUID_RX, BLECharacteristic::PROPERTY_WRITE);   // commandes (Write)
  caracRX->setCallbacks(new EvenementsEcriture());                // appelee a chaque ecriture
  service->start();                                               // le service est actif
  BLEAdvertising* diffusion = BLEDevice::getAdvertising();        // annonces BLE
  diffusion->addServiceUUID(UUID_SERVICE);                        // on annonce notre service
  BLEDevice::startAdvertising();                                  // l'ESP32 devient visible
  SerialBT.begin(NOM_BLUETOOTH);                                  // Bluetooth Classic, meme nom
  SerialBT.setTimeout(100);                                       // 100 ms max pour lire une ligne
  Serial.println("Bluetooth pret (Classic et BLE) : " NOM_BLUETOOTH);   // trace
}

void lireBluetooth() {
  bool client = SerialBT.hasClient();                             // un telephone en Classic ?
  if (client != classicConnecte) {                                // l'etat a change
    classicConnecte = client;                                     // on memorise
    Serial.println(client ? "[Classic] telephone connecte" : "[Classic] telephone deconnecte");   // trace
    if (!client && canalDuNonce == CANAL_CLASSIC) {               // deconnexion en Classic
      nonceCourant = "";                                          // le defi ne survit pas
    }
  }
  if (SerialBT.available()) {                                     // du texte est arrive en Classic
    String ligne = SerialBT.readStringUntil('\n');                // lecture jusqu'a la fin de ligne
    traiterCommande(ligne, CANAL_CLASSIC);                        // traitement
  }

  if (commandeBLEArrivee) {                                       // une commande BLE attend
    String ligne = commandeBLE;                                   // on la prend
    commandeBLEArrivee = false;                                   // la place est libre
    traiterCommande(ligne, CANAL_BLE);                            // traitement
  }

  if (relancerDiffusion) {                                        // un telephone BLE vient de partir
    relancerDiffusion = false;                                    // on ne le fait qu'une fois
    if (canalDuNonce == CANAL_BLE) {                              // le defi venait du BLE
      nonceCourant = "";                                          // il ne survit pas
    }
    delay(300);                                                   // la pile finit la deconnexion
    BLEDevice::startAdvertising();                                // l'ESP32 redevient visible
    Serial.println("[BLE] diffusion relancee");                   // trace
  }
}

// ===== Demarrage =====
void setup() {
  Serial.begin(115200);                       // moniteur serie
  pinMode(PIN_IR_ENTREE, INPUT_PULLUP);       // entree du capteur IR1
  pinMode(PIN_IR_SORTIE, INPUT_PULLUP);       // entree du capteur IR2
  myServo.attach(SERVO_PIN);                  // branchement du servo
  myServo.write(ANGLE_FERME);                 // barriere fermee au demarrage

  demarrerBluetooth();                        // le Bluetooth d'abord : il marche sans reseau

  WiFi.begin(WIFI_SSID, WIFI_PASS);           // connexion au Wi-Fi
  Serial.print("Connexion Wi-Fi");            // trace
  unsigned long debut = millis();             // debut de l'attente
  while (WiFi.status() != WL_CONNECTED && millis() - debut < DELAI_WIFI_MS) {   // 10 s au maximum
    delay(500);                               // on attend
    Serial.print(".");                        // un point par essai
  }
  Serial.println();                           // fin de ligne

  configTime(0, 0, "pool.ntp.org", "time.google.com");   // heure UTC par NTP, continue en arriere-plan

  if (WiFi.status() == WL_CONNECTED) {        // le Wi-Fi est la
    Serial.print("Wi-Fi OK, IP : ");          // trace
    Serial.println(WiFi.localIP());           // adresse IP obtenue
    Serial.print("Synchronisation de l'heure");   // trace
    debut = millis();                         // debut de l'attente
    while (time(nullptr) < 1700000000 && millis() - debut < DELAI_HEURE_MS) {   // 10 s au maximum
      delay(500);                             // on attend
      Serial.print(".");                      // un point par essai
    }
    Serial.println(time(nullptr) < 1700000000 ? " echec" : " OK");   // resultat
  } else {                                    // pas de Wi-Fi
    Serial.println("Pas de Wi-Fi : mode degrade, commande par Bluetooth seulement");   // trace
  }

#if UTILISER_TLS
  tcp.setCACert(CA_CERT);                     // on verifie le certificat du broker (pas de setInsecure)
  tcp.setHandshakeTimeout(5);                 // un broker injoignable ne gele pas la barriere
#endif
  mqtt.setServer(MQTT_HOST, MQTT_PORT);       // adresse du broker
  mqtt.setCallback(reception);                // fonction appelee a chaque message
  mqtt.setSocketTimeout(5);                   // 5 s max pour une operation reseau

  Serial.print("Memoire libre : ");           // trace utile avec Wi-Fi et Bluetooth ensemble
  Serial.println(ESP.getFreeHeap());          // octets libres
}

// ===== Boucle principale =====
void loop() {
  if (WiFi.status() == WL_CONNECTED) {                    // MQTT seulement si le Wi-Fi est la
    if (!mqtt.connected()) {                              // connexion MQTT tombee
      if (millis() - dernierEssai > PAUSE_MQTT_MS) {      // un essai toutes les 5 secondes
        dernierEssai = millis();                          // on note l'heure de l'essai
        connexionMQTT();                                  // nouvelle tentative
      }
    }
    mqtt.loop();                                          // traitement des messages MQTT
  }
  lireBluetooth();                                        // commandes Classic et BLE
  gererCycle();                                           // suivi du passage et fermeture automatique
  surveillerCapteurs();                                   // publication des capteurs s'ils changent
}