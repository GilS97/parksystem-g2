// app.js - ParkSystem : ouvrir / fermer la barriere, accuse de reception, retour d'etat
// Liaison : MQTT sur WebSocket (bibliotheque MQTT.js, fichier mqtt.min.js)

// Les reglages viennent de la page Parametres (voir config.js)
const CONFIG = chargerConfig();
const BASE = "PARK/" + CONFIG.groupe;
const DELAI_ACK_MS = 5000;     // au-dela, on considere que la barriere ne repond pas

const elConnexion = document.getElementById("connexion");
const elEtat      = document.getElementById("etat");
const elEtatHeure = document.getElementById("etat-heure");
const elAck       = document.getElementById("ack");
const btnOuvrir   = document.getElementById("ouvrir");
const btnFermer   = document.getElementById("fermer");

document.getElementById("groupe").textContent = " " + CONFIG.groupe;

// Rappel des reglages en bas de page, pour voir tout de suite sur quel broker on est
document.getElementById("info-broker").textContent = urlBroker(CONFIG);
document.getElementById("info-topics").textContent = BASE + "/CMD, /ACK, /STATE";

let requestIdEnAttente = "";   // request_id de la commande dont on attend l'ACK
let minuterieAck = null;
let compteur = 0;              // sert a fabriquer des request_id differents

function heure() {
  return new Date().toLocaleTimeString("fr-FR");
}

// Affiche le texte de l'accuse de reception. classe = "ok", "refus", "attente" ou ""
function afficherAck(texte, classe) {
  elAck.textContent = texte;
  elAck.className = "ack " + classe;
}

// Les boutons ne servent que si on est connecte et qu'on n'attend pas deja un ACK
function majBoutons() {
  const utilisable = client.connected && requestIdEnAttente === "";
  btnOuvrir.disabled = !utilisable;
  btnFermer.disabled = !utilisable;
}

// ----- Connexion au broker -----

const options = optionsMqtt(CONFIG, "web");
options.reconnectPeriod = 2000;   // nouvel essai toutes les 2 secondes apres une coupure
const client = mqtt.connect(urlBroker(CONFIG), options);

client.on("connect", () => {
  elConnexion.textContent = "Connecté";
  elConnexion.className = "pastille en-ligne";
  client.subscribe(BASE + "/STATE");
  client.subscribe(BASE + "/ACK");
  majBoutons();
});

client.on("reconnect", () => {
  elConnexion.textContent = "Reconnexion…";
  elConnexion.className = "pastille attente";
});

client.on("close", () => {
  elConnexion.textContent = "Déconnecté";
  elConnexion.className = "pastille hors-ligne";

  // Sans connexion, l'etat affiche n'est plus garanti
  elEtat.classList.add("non-confirme");

  if (requestIdEnAttente !== "") {
    clearTimeout(minuterieAck);
    requestIdEnAttente = "";
    afficherAck("Connexion perdue avant l'accusé de réception", "refus");
  }
  majBoutons();
});

// ----- Reception : ACK et STATE -----

client.on("message", (topic, data) => {
  // Les messages sont en JSON ; on ignore ce qui ne l'est pas
  let msg;
  try {
    msg = JSON.parse(data.toString());
  } catch (e) {
    return;
  }

  if (topic === BASE + "/ACK") {
    recevoirAck(msg);
  } else if (topic === BASE + "/STATE") {
    recevoirEtat(msg);
  }
});

// ACK : {"request_id":"...","status":"OK" ou "REFUS","reason":"..."}
function recevoirAck(msg) {
  // On ne s'occupe que de l'ACK de notre propre commande
  if (msg.request_id !== requestIdEnAttente) {
    return;
  }

  clearTimeout(minuterieAck);
  requestIdEnAttente = "";

  if (msg.status === "OK") {
    afficherAck("Commande reçue par la barrière à " + heure(), "ok");
  } else {
    afficherAck("Commande refusée : " + msg.reason, "refus");
  }
  majBoutons();
}

// STATE : {"state":"OUVERTE" ou "FERMEE","request_id":"..."}
function recevoirEtat(msg) {
  const etat = String(msg.state || "INCONNU");

  let classe = "inconnu";
  if (etat === "OUVERTE") {
    classe = "ouverte";
  } else if (etat === "FERMEE") {
    classe = "fermee";
  }

  // textContent : un message recu ne peut pas injecter de HTML dans la page
  elEtat.textContent = etat;
  elEtat.className = "etat " + classe;
  elEtatHeure.textContent = "Dernier état reçu à " + heure();
}

// ----- Envoi d'une commande -----

// action vaut "OUVRIR" ou "FERMER"
function commande(action) {
  if (!client.connected || requestIdEnAttente !== "") {
    return;
  }

  // Identifiant unique : l'heure en millisecondes + un compteur
  compteur = compteur + 1;
  const requestId = "req-" + Date.now() + "-" + compteur;

  const message = {
    request_id: requestId,
    action: action,
    user_id: CONFIG.userId,
    issued_at: new Date().toISOString().slice(0, 19) + "Z"   // ex : 2026-11-27T12:49:07Z
  };

  requestIdEnAttente = requestId;
  majBoutons();   // evite le double clic pendant l'attente
  afficherAck("Commande " + action + " envoyée, en attente de la barrière…", "attente");

  // retain false : une commande ne doit jamais etre rejouee plus tard
  client.publish(BASE + "/CMD", JSON.stringify(message), { qos: 1, retain: false });

  // Si l'ESP32 ne repond pas, on le dit et on libere les boutons
  minuterieAck = setTimeout(() => {
    requestIdEnAttente = "";
    afficherAck("Pas de réponse de la barrière", "refus");
    majBoutons();
  }, DELAI_ACK_MS);
}

btnOuvrir.addEventListener("click", () => commande("OUVRIR"));
btnFermer.addEventListener("click", () => commande("FERMER"));
