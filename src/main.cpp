#include <Arduino.h>
#include <ESP32Servo.h>
#include <WiFi.h>
#include <WiFiClientSecure.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>
#include "secrets.h"
#include <time.h>


#define PIN_IR_ENTREE 32
#define PIN_IR_SORTIE 33

// ----- Reseau -----
// Les deux communications cohabitent sur le broker : en clair (1883) et chiffree (8883).
// On choisit ici celle que l'ESP32 utilise. Les topics sont les memes dans les deux cas.
#define UTILISER_TLS 1     // 0 = en clair (1883)   1 = chiffre TLS (8883)
                           // passer a 1 seulement apres avoir colle le certificat dans CA_CERT

const char* MQTT_HOST = "broker.hivemq.com";   // broker public

#if UTILISER_TLS
  const uint16_t MQTT_PORT = 8883;
#else
  const uint16_t MQTT_PORT = 1883;
#endif

// Certificat racine de l'autorite qui a signe le certificat de broker.hivemq.com.
// C'est un certificat PUBLIC (pas un secret), il peut rester dans le code.
// Pour le trouver : openssl s_client -connect broker.hivemq.com:8883 -showcerts

// ----- Topics (G2 = notre binome) -----
const char* TOPIC_CMD    = "PARK/G2/CMD";     // on recoit les commandes ici
const char* TOPIC_ACK    = "PARK/G2/ACK";     // on repond "bien recu" ou "refuse"
const char* TOPIC_STATE  = "PARK/G2/STATE";   // on annonce l'etat de la barriere
const char* TOPIC_STATUS = "PARK/G2/STATUS";  // on signale les evenements et les defauts

// ----- Servo -----
#define SERVO_PIN 13
#define ANGLE_OUVERT 90
#define ANGLE_FERME 179

#if UTILISER_TLS
  WiFiClientSecure tcp;            // liaison chiffree
#else
  WiFiClient tcp;                  // liaison en clair
#endif
PubSubClient mqtt(tcp);
Servo myServo;

String etatBarriere = "FERMEE";    // etat courant, mis a jour a chaque mouvement
String dernierRequestId = "";      // sert a ne pas executer deux fois la meme commande
unsigned long dernierEssai = 0;    // date du dernier essai de connexion MQTT

// ----- Capteurs -----
// Pour afficher une animation visuelle de l'état des capteurs sur la page web
const char* TOPIC_SENSORS = "PARK/G2/SENSORS";

bool ancienIn = false;    // derniere valeur envoyee pour chaque capteur
bool ancienOut = false;

// ----- Cycle de passage (voir la section "GESTION DU PETIT TRAIN" plus bas) -----
// Etats possibles : FERMEE, OUVERTURE, OUVERTE, ATTENTE_PASSAGE, FERMETURE, DEFAUT
String etatCycle = "FERMEE";

// Les deux memoires demandees par le cours
bool cycleAutorise = false;          // une commande valide a autorise UN passage
bool passageIR2Vu = false;           // la voiture autorisee a ete vue par IR2 (sortie)

bool ir1Liberee = false;             // la voiture autorisee a quitte IR1 (entree)
bool secondVehiculeSignale = false;  // pour ne signaler qu'une fois le passage supplementaire
bool doublePresenceSignalee = false; // pour ne signaler qu'une fois IR1=1 et IR2=1
String requestIdPassage = "";        // commande qui a ouvert la barriere
String raisonDefaut = "";            // pourquoi on est en defaut
unsigned long debutPassage = 0;      // moment de l'ouverture
unsigned long debutPresence = 0;     // depuis quand un faisceau est coupe sans interruption
unsigned long debutVoieLibre = 0;    // depuis quand les deux faisceaux sont libres

#define DELAI_LIBRE_MS   1500    // voie libre pendant 1,5 s avant de fermer
#define DELAI_ABANDON_MS 20000   // si personne ne passe en 20 s, on referme
#define DELAI_BLOCAGE_MS 30000   // faisceau coupe plus de 30 s : capteur bloque, defaut
#define DUREE_MOUVEMENT_MS 700   // temps que met le servo pour ouvrir ou fermer

// Envoie l'accuse de reception.
// statut vaut "OK" ou "REFUS", raison explique pourquoi.
void envoyerAck(String requestId, String statut, String raison) {
  JsonDocument doc;
  doc["request_id"] = requestId;
  doc["status"] = statut;
  doc["reason"] = raison;

  String texte;
  serializeJson(doc, texte);
  mqtt.publish(TOPIC_ACK, texte.c_str());

  Serial.print("ACK envoye : ");
  Serial.println(texte);
}

// true = faisceau coupe = voiture presente (niveau electrique 0 sur nos modules)
bool presenceVoitureIn() {
  return digitalRead(PIN_IR_ENTREE) == 0;
}
bool presenceVoitureOut() {
  return digitalRead(PIN_IR_SORTIE) == 0;
}

// Envoie l'etat de la barriere.
// On remet le request_id pour savoir quelle commande a donne cet etat.
void envoyerEtat(String requestId) {
  JsonDocument doc;
  doc["state"] = etatBarriere;       // position : OUVERTE ou FERMEE
  doc["cycle"] = etatCycle;          // ou on en est dans le cycle de passage
  doc["passage"] = passageIR2Vu;     // vrai si la voiture a ete vue a la sortie
  doc["request_id"] = requestId;

  String texte;
  serializeJson(doc, texte);
  mqtt.publish(TOPIC_STATE, texte.c_str());

  Serial.print("Etat envoye : ");
  Serial.println(texte);
}

void ouvrirBarriere() {
  myServo.write(ANGLE_OUVERT);
  delay(DUREE_MOUVEMENT_MS);       // on laisse le temps au servo d'arriver
  etatBarriere = "OUVERTE";        // attention : c'est la consigne, pas une mesure
}

void fermerBarriere() {
  myServo.write(ANGLE_FERME);
  delay(DUREE_MOUVEMENT_MS);
  etatBarriere = "FERMEE";
}


// =====================================================================================
//  GESTION DU PETIT TRAIN  (seance 5, partie 2)
// =====================================================================================
//
//  Le probleme : un deuxieme vehicule profite de l'ouverture accordee au premier.
//
//  Les capteurs
//    IR1 = capteur d'entree, DEVANT la barriere  -> presenceVoitureIn()
//    IR2 = capteur de sortie, APRES la barriere  -> presenceVoitureOut()
//
//    IR1  IR2   Interpretation
//     0    0    aucune presence : on decide avec la memoire du cycle
//     1    0    vehicule en attente : ouverture possible sur ordre valide
//     0    1    franchissement, zone aval occupee : fermeture interdite
//     1    1    situation ambigue (deux vehicules, vehicule long ou defaut) :
//               fermeture interdite, evenement signale
//
//  Les regles appliquees
//    R1  Une autorisation = UN passage. On ouvre seulement si IR1 voit un vehicule,
//        si la commande est valide, si aucun cycle n'est en cours et sans defaut.
//    R2  Apres l'ouverture on memorise le cycle (cycleAutorise) et on attend que
//        IR2 confirme le franchissement (passageIR2Vu).
//    R3  On ferme seulement si IR2 a ete active PUIS libere, avec IR1 libre et IR2 libre.
//        L'etat des deux capteurs a un instant donne ne suffit donc pas : il faut
//        la memoire passageIR2Vu pour savoir si la voiture est deja passee ou non.
//    R4  On ne ferme JAMAIS sur une presence, meme si on soupconne une fraude.
//        Si un vehicule apparait pendant la fermeture, on rouvre.
//    R5  Un faisceau coupe trop longtemps = capteur bloque -> DEFAUT, fermeture inhibee.
//
//  Comment on repere le petit train
//    La voiture autorisee coupe IR1, puis le libere en avancant (ir1Liberee).
//    Si IR1 est de nouveau coupe avant la fermeture, c'est un AUTRE vehicule :
//    on publie l'evenement PASSAGE_SUPPLEMENTAIRE sur le topic STATUS.
//    On ne peut pas l'arreter sans danger, donc on le signale et on le trace.
//
//  Les etats du cycle (variable etatCycle)
//    FERMEE           repos, on attend une commande
//    OUVERTURE        le servo monte
//    ATTENTE_PASSAGE  barriere ouverte pour la voiture autorisee, on surveille IR1 et IR2
//    FERMETURE        le servo descend, on surveille encore les capteurs
//    OUVERTE          rouverte apres une detection pendant la fermeture, on attend la voie libre
//    DEFAUT           anomalie : plus d'ouverture, il faut une commande FERMER voie libre
//
//  Limites (a expliquer dans le compte rendu)
//    - Deux vehicules pare-chocs contre pare-chocs : IR1 n'est jamais libere entre
//      les deux, on ne peut pas les distinguer d'un seul vehicule long.
//    - IR1=1 et IR2=1 ne prouve pas un petit train : on le signale (DOUBLE_PRESENCE)
//      mais on n'accuse pas.
//    - Entre les deux capteurs il y a une zone que personne ne voit : un vehicule
//      arrete exactement la n'est pas detecte.
//    - En vrai il faudrait une boucle inductive, un rideau de faisceaux ou une camera.
// =====================================================================================

// Signale un evenement ou un defaut : {"status":"ONLINE","fault":"...","request_id":"..."}
void envoyerEvenement(String nom) {
  JsonDocument doc;
  doc["status"] = "ONLINE";
  doc["fault"] = nom;
  doc["request_id"] = requestIdPassage;

  String texte;
  serializeJson(doc, texte);
  mqtt.publish(TOPIC_STATUS, texte.c_str());

  Serial.print("EVENEMENT : ");
  Serial.println(texte);
}

// Passe en defaut : la barriere reste ou elle est, plus aucune ouverture n'est acceptee.
void declarerDefaut(String raison) {
  etatCycle = "DEFAUT";
  raisonDefaut = raison;
  cycleAutorise = false;
  envoyerEvenement(raison);
  envoyerEtat(requestIdPassage);
}

// Demarre un cycle pour UNE voiture (regles R1 et R2). Appelee par reception().
void demarrerCycle(String requestId) {
  requestIdPassage = requestId;
  cycleAutorise = true;
  passageIR2Vu = false;
  ir1Liberee = false;
  secondVehiculeSignale = false;
  doublePresenceSignalee = false;
  debutPresence = 0;
  debutVoieLibre = 0;

  etatCycle = "OUVERTURE";
  ouvrirBarriere();

  etatCycle = "ATTENTE_PASSAGE";
  debutPassage = millis();
}

// Ferme en surveillant les capteurs pendant tout le mouvement (regle R4).
// Renvoie true si la barriere est fermee, false si on a du rouvrir.
bool fermerSousSurveillance() {
  etatCycle = "FERMETURE";
  myServo.write(ANGLE_FERME);

  unsigned long debut = millis();
  while (millis() - debut < DUREE_MOUVEMENT_MS) {
    if (presenceVoitureIn() || presenceVoitureOut()) {
      // Quelqu'un arrive pendant la descente : on remonte tout de suite
      myServo.write(ANGLE_OUVERT);
      delay(DUREE_MOUVEMENT_MS);
      etatBarriere = "OUVERTE";
      etatCycle = "OUVERTE";
      debutPresence = 0;
      debutVoieLibre = 0;
      envoyerEvenement("DETECTION_PENDANT_FERMETURE");
      envoyerEtat(requestIdPassage);
      return false;
    }
    delay(10);
  }

  etatBarriere = "FERMEE";
  etatCycle = "FERMEE";
  cycleAutorise = false;
  envoyerEtat(requestIdPassage);
  return true;
}

// Appelee en boucle : suit la voiture autorisee, repere un second vehicule,
// et referme quand les regles R3 et R4 le permettent.
void gererCycle() {
  // On ne surveille que lorsque la barriere est ouverte
  if (etatCycle != "ATTENTE_PASSAGE" && etatCycle != "OUVERTE") {
    return;
  }

  bool ir1 = presenceVoitureIn();
  bool ir2 = presenceVoitureOut();

  // --- Regle R5 : capteur bloque ---
  if (ir1 || ir2) {
    debutVoieLibre = 0;
    if (debutPresence == 0) {
      debutPresence = millis();
    }
    if (millis() - debutPresence > DELAI_BLOCAGE_MS) {
      declarerDefaut("CAPTEUR_BLOQUE");
      return;
    }
  } else {
    debutPresence = 0;
    if (debutVoieLibre == 0) {
      debutVoieLibre = millis();
    }
  }

  if (etatCycle == "ATTENTE_PASSAGE") {
    // La voiture autorisee a-t-elle quitte IR1 ?
    if (!ir1 && !ir1Liberee) {
      ir1Liberee = true;
      Serial.println("IR1 libere par la voiture autorisee");
    }

    // A-t-elle ete vue par IR2 ? (memoire passage_IR2_vu)
    if (ir2 && !passageIR2Vu) {
      passageIR2Vu = true;
      Serial.println("Passage constate : voiture vue par IR2");
    }

    // IR1=1 et IR2=1 : ambigu, on le note sans conclure
    if (ir1 && ir2 && !doublePresenceSignalee) {
      doublePresenceSignalee = true;
      envoyerEvenement("DOUBLE_PRESENCE");
    }

    // Petit train : IR1 coupe a nouveau apres avoir ete libere = un autre vehicule
    if (ir1Liberee && ir1 && !secondVehiculeSignale) {
      secondVehiculeSignale = true;
      envoyerEvenement("PASSAGE_SUPPLEMENTAIRE");
    }
  }

  // --- Regle R4 : tant qu'un faisceau est coupe, fermeture interdite ---
  if (ir1 || ir2) {
    return;
  }

  unsigned long libreDepuis = millis() - debutVoieLibre;

  if (etatCycle == "ATTENTE_PASSAGE") {
    // --- Regle R3 : IR2 a ete active puis libere, IR1 libre, IR2 libre ---
    if (passageIR2Vu && libreDepuis > DELAI_LIBRE_MS) {
      Serial.println("Passage termine, fermeture");
      cycleAutorise = false;        // l'autorisation est consommee
      fermerSousSurveillance();
    }
    // Personne n'est passe : la voiture est repartie, on annule le cycle
    else if (!passageIR2Vu && millis() - debutPassage > DELAI_ABANDON_MS) {
      Serial.println("Aucun passage, fermeture");
      cycleAutorise = false;
      fermerSousSurveillance();
    }
  }
  else {
    // Etat OUVERTE : on avait du rouvrir, on retente quand la voie est libre
    if (libreDepuis > DELAI_LIBRE_MS) {
      Serial.println("Voie libre, nouvelle tentative de fermeture");
      fermerSousSurveillance();
    }
  }
}
// ============================ fin de la gestion du petit train ============================


// Appelee automatiquement par la bibliotheque quand un message arrive.
void reception(char* topic, byte* payload, unsigned int length) {
  // On ne traite que les commandes
  if (String(topic) != TOPIC_CMD) {
    return;
  }

  Serial.print("Commande recue : ");
  Serial.write(payload, length);
  Serial.println();

  // 1) Est-ce que c'est bien du JSON ?
  JsonDocument doc;
  DeserializationError erreur = deserializeJson(doc, payload, length);
  if (erreur) {
    envoyerAck("", "REFUS", "JSON_INVALIDE");
    return;
  }

  // 2) On recupere les champs. S'il en manque un, on obtient une chaine vide.
  String requestId = doc["request_id"] | "";
  String action    = doc["action"]     | "";
  String userId    = doc["user_id"]    | "";
  String issuedAt  = doc["issued_at"]  | "";

  if (requestId == "" || action == "" || userId == "" || issuedAt == "") {
    envoyerAck(requestId, "REFUS", "CHAMP_MANQUANT");
    return;
  }

  // 3) Meme request_id que la derniere fois = message rejoue, on ne refait rien
  if (requestId == dernierRequestId) {
    envoyerAck(requestId, "REFUS", "DEJA_TRAITEE");
    return;
  }

    // 4) L'action doit etre connue
  if (action != "OUVRIR" && action != "FERMER" && action != "LIRE_ETAT") {
    envoyerAck(requestId, "REFUS", "ACTION_INCONNUE");
    return;
  }

  // LIRE_ETAT ne bouge rien : on renvoie juste l'etat actuel
  if (action == "LIRE_ETAT") {
    envoyerAck(requestId, "OK", "COMMANDE_ACCEPTEE");
    envoyerEtat(requestId);
    return;
  }

  // 5) On lit les capteurs une seule fois, AVANT de repondre
  bool voitureIn  = presenceVoitureIn();
  bool voitureOut = presenceVoitureOut();

  if (action == "OUVRIR" && etatCycle == "DEFAUT") {
    envoyerAck(requestId, "REFUS", "SYSTEME_EN_DEFAUT");
    return;
  }
  // Une autorisation = un passage : pas de nouvelle ouverture pendant un cycle
  if (action == "OUVRIR" && etatCycle != "FERMEE") {
    envoyerAck(requestId, "REFUS", "CYCLE_EN_COURS");
    return;
  }
  if (action == "OUVRIR" && !voitureIn) {
    envoyerAck(requestId, "REFUS", "VOITURE_ABSENTE");
    return;
  }
  if (action == "FERMER" && (voitureIn || voitureOut)) {
    envoyerAck(requestId, "REFUS", "ATTENTE_PASSAGE");
    return;
  }

  // 6) La commande est acceptee : un seul ACK, puis le mouvement
  dernierRequestId = requestId;
  envoyerAck(requestId, "OK", "COMMANDE_ACCEPTEE");

  if (action == "OUVRIR") {
    // On demarre le cycle : gererCycle() fermera toute seule ensuite
    demarrerCycle(requestId);
    envoyerEtat(requestId);
  } else {
    // Fermeture manuelle, voie libre : elle sert aussi a sortir d'un defaut
    requestIdPassage = requestId;
    cycleAutorise = false;
    raisonDefaut = "";
    fermerSousSurveillance();   // publie l'etat elle-meme
  }
}

// Envoie {"ir_entree":true,"ir_sortie":false}. true = faisceau coupe.
// Le message est conserve par le broker (true a la fin) : une page qui
// s'ouvre plus tard recoit tout de suite la derniere valeur.
void envoyerCapteurs() {
  JsonDocument doc;
  doc["ir_entree"] = ancienIn;
  doc["ir_sortie"] = ancienOut;

  String texte;
  serializeJson(doc, texte);
  mqtt.publish(TOPIC_SENSORS, texte.c_str(), true);
}

// A appeler dans loop() : on ne publie que si un capteur a change
void surveillerCapteurs() {
  bool in = presenceVoitureIn();
  bool out = presenceVoitureOut();

  if (in != ancienIn || out != ancienOut) {
    ancienIn = in;
    ancienOut = out;

    Serial.print("Capteurs : IR entree = ");
    Serial.print(in);
    Serial.print("   IR sortie = ");
    Serial.println(out);

    envoyerCapteurs();
  }
}
void connexionMQTT() {
  // Chaque client doit avoir un identifiant different sur le broker,
  // on utilise donc l'adresse MAC de la carte.
  String clientId = "ESP32-G2-" + String((uint32_t)ESP.getEfuseMac(), HEX);
    Serial.print("Broker vise : ");
    Serial.print(MQTT_HOST);
    Serial.print(":");
    Serial.println(MQTT_PORT);

  if (mqtt.connect(clientId.c_str())) {
    Serial.print("MQTT connecte sur le port ");
    Serial.println(MQTT_PORT);
    mqtt.subscribe(TOPIC_CMD);     //  abonné au topic des commandes pour écouter les commandes
    envoyerEtat("demarrage");      // on annonce l'etat des la connexion
    envoyerCapteurs();             // on envoie les valeurs initiales des capteurs
  } else {
    Serial.print("Echec MQTT, code ");
    Serial.println(mqtt.state());
    

#if UTILISER_TLS
    // En TLS on affiche aussi la raison (certificat refuse, heure fausse...)
    char detail[100];
    tcp.lastError(detail, sizeof(detail));
    Serial.print("Erreur TLS : ");
    Serial.println(detail);
#endif
  }
}

void setup() {
  Serial.begin(115200);

  myServo.attach(SERVO_PIN);
  myServo.write(ANGLE_FERME);      // barriere fermee au demarrage, par securite

  WiFi.begin(WIFI_SSID, WIFI_PASS);
  Serial.print("Connexion Wi-Fi");
  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    Serial.print(".");
  }
  Serial.println();
  Serial.print("Wi-Fi OK, IP : ");
  Serial.println(WiFi.localIP());

#if UTILISER_TLS
  // L'heure doit etre juste pour verifier les dates de validite du certificat
  configTime(0, 0, "pool.ntp.org");
  Serial.print("Synchronisation de l'heure");
  while (time(nullptr) < 1700000000) {
    delay(500);
    Serial.print(".");
  }
  Serial.println(" OK");

  // On ne fait confiance qu'a cette autorite. Pas de setInsecure() :
  // sans verification du certificat, le test TLS ne serait pas valide.
  tcp.setCACert(CA_CERT);
#endif

  mqtt.setServer(MQTT_HOST, MQTT_PORT);
  mqtt.setCallback(reception);

  //Initialisation des pins data des Capteurs IR
  pinMode(PIN_IR_ENTREE, INPUT_PULLUP);
  pinMode(PIN_IR_SORTIE, INPUT_PULLUP);
}

void loop() {
  // Si la connexion MQTT est tombee, on reessaie toutes les 2 secondes
  if (!mqtt.connected()) {
    if (millis() - dernierEssai > 2000) {
      dernierEssai = millis();
      connexionMQTT();
    }
  }

  mqtt.loop();
  gererCycle();
  surveillerCapteurs();
}