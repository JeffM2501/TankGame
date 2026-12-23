# The central service image. Build from the repository root, so the chat
# filter list can be copied in:
#   docker build -f services/central/Dockerfile -t tankgame-central .
FROM mcr.microsoft.com/dotnet/sdk:10.0 AS build
WORKDIR /src
COPY services/central/TankGame.Central/ TankGame.Central/
RUN dotnet publish TankGame.Central -c Release -o /app --no-self-contained

FROM mcr.microsoft.com/dotnet/aspnet:10.0
WORKDIR /app
COPY --from=build /app .
COPY data/chat/filter.json data/chat/filter.json
ENV ASPNETCORE_URLS=http://0.0.0.0:8080 \
    ASPNETCORE_ENVIRONMENT=Production
EXPOSE 8080
# The image's unprivileged user.
USER $APP_UID
ENTRYPOINT ["dotnet", "TankGame.Central.dll"]
