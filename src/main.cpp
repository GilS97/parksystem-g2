#include <Arduino.h>
#include <ESP32Servo.h>
#include <WiFi.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>
#include "secrets.h"

#define PIN_IR_ENTREE 32
#define PIN_IR_SORTIE 33

// ----- Reseau -----
const char* MQTT_HOST = "broker.hivemq.com";   // broker public
const uint16_t MQTT_PORT = 1883;

// ----- Topics (G2 = notre binome) -----
const char* TOPIC_CMD   = "PARK/G2/CMD";     // on recoit les commandes ici
const char* TOPIC_ACK   = "PARK/G2/ACK";     // on repond "bien recu" ou "refuse"
const char* TOPIC_STATE = "PARK/G2/STATE";   // on annonce l'etat de la barriere

// ----- Servo -----
#define SERVO_PIN 13
#define ANGLE_OUVERT 90
#define ANGLE_FERME 179

WiFiClient tcp;
PubSubClient mqtt(tcp);
Servo myServo;

String etatBarriere = "FERMEE";    // etat courant, mis a jour a chaque mouvement
String dernierRequestId = "";      // sert a ne pas executer deux fois la meme commande
unsigned long dernierEssai = 0;    // date du dernier essai de connexion MQTT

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

bool presenceVoitureIn() {
  Serial.print("Lecture IR entree : ");
  Serial.println(digitalRead(PIN_IR_ENTREE));
  return digitalRead(PIN_IR_ENTREE) == 0;
}
bool presenceVoitureOut() {
  Serial.print("Lecture IR sortie : ");
  Serial.println(digitalRead(PIN_IR_SORTIE));
  return digitalRead(PIN_IR_SORTIE) == 0;
}

// Envoie l'etat de la barriere.
// On remet le request_id pour savoir quelle commande a donne cet etat.
void envoyerEtat(String requestId) {
  JsonDocument doc;
  doc["state"] = etatBarriere;
  doc["request_id"] = requestId;

  String texte;
  serializeJson(doc, texte);
  mqtt.publish(TOPIC_STATE, texte.c_str());

  Serial.print("Etat envoye : ");
  Serial.println(texte);
}

void ouvrirBarriere() {
  myServo.write(ANGLE_OUVERT);
  delay(700);                      // on laisse le temps au servo d'arriver
  etatBarriere = "OUVERTE";        // attention : c'est la consigne, pas une mesure
}

void fermerBarriere() {
  myServo.write(ANGLE_FERME);
  delay(700);
  etatBarriere = "FERMEE";
}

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
  

  dernierRequestId = requestId;
  envoyerAck(requestId, "OK", "COMMANDE_ACCEPTEE");

  // LIRE_ETAT ne bouge rien : on renvoie juste l'etat actuel
  if (action == "OUVRIR" && presenceVoitureIn() ) {
    ouvrirBarriere();
    
  } 
  else if (action == "OUVRIR" && !presenceVoitureIn()) {
    envoyerAck(requestId,"REFUS", "VOITURE_ABSENTE");
  }
  else if (action == "FERMER" && (presenceVoitureIn() || presenceVoitureOut()))
  {
    envoyerAck(requestId, "REFUS", "ATTENTE_PASSAGE");
  }
  else if (action == "FERMER" && !presenceVoitureOut() && !presenceVoitureIn()) {
    fermerBarriere();
  }

  envoyerEtat(requestId);
}

void connexionMQTT() {
  // Chaque client doit avoir un identifiant different sur le broker,
  // on utilise donc l'adresse MAC de la carte.
  String clientId = "ESP32-G2-" + String((uint32_t)ESP.getEfuseMac(), HEX);

  if (mqtt.connect(clientId.c_str())) {
    Serial.println("MQTT connecte");
    mqtt.subscribe(TOPIC_CMD);     //  abonné au topic des commandes pour écouter les commandes
    envoyerEtat("demarrage");      // on annonce l'etat des la connexion
  } else {
    Serial.print("Echec MQTT, code ");
    Serial.println(mqtt.state());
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
}
